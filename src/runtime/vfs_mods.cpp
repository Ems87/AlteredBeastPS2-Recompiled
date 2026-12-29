#include "vfs_mods.h"

#include <algorithm>
#include <cctype>
#include <iostream>

namespace ab_runtime {

namespace {

std::filesystem::path g_mods_root = "mods";
std::filesystem::path g_assets_root = std::filesystem::path("data") / "assets";

bool starts_with_icase(const std::string& str, const std::string& prefix) {
    if (str.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(str[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

void vfs_set_directories(const std::filesystem::path& mods_root,
                         const std::filesystem::path& assets_root) {
    g_mods_root = mods_root;
    g_assets_root = assets_root;
}

std::string vfs_normalize_relative_path(const std::string& raw_path) {
    std::string cleaned = raw_path;

    // Remove prefixos comuns de dispositivos PS2 (cdrom0:, host0:, etc.)
    const char* prefixes[] = {"cdrom0:", "cdrom:", "host0:", "host:"};
    for (const char* prefix : prefixes) {
        if (starts_with_icase(cleaned, prefix)) {
            cleaned.erase(0, std::char_traits<char>::length(prefix));
            break;
        }
    }

    // Padroniza separadores para '/'
    std::replace(cleaned.begin(), cleaned.end(), '\\', '/');

    // Remove sufixo de versão ISO 9660 (ex.: ";1")
    const size_t semicolon_pos = cleaned.rfind(';');
    if (semicolon_pos != std::string::npos) {
        bool only_digits = (semicolon_pos + 1 < cleaned.size());
        for (size_t i = semicolon_pos + 1; i < cleaned.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(cleaned[i]))) {
                only_digits = false;
                break;
            }
        }
        if (only_digits) {
            cleaned.erase(semicolon_pos);
        }
    }

    // Remove barras iniciais para garantir caminho estritamente relativo
    while (!cleaned.empty() && cleaned.front() == '/') {
        cleaned.erase(cleaned.begin());
    }

    // Normaliza segmentos redundantes (., ..) mantendo segurança contra path traversal
    std::filesystem::path rel = std::filesystem::path(cleaned).lexically_normal();
    std::filesystem::path safe_rel;
    for (const auto& part : rel) {
        if (part == "." || part == ".." || part.empty()) {
            continue;
        }
        safe_rel /= part;
    }

    return safe_rel.generic_string();
}

std::string resolve_game_file(const std::string& relative_path) {
    const std::string normalized = vfs_normalize_relative_path(relative_path);
    const std::filesystem::path rel_fs(normalized);

    const std::filesystem::path mod_candidate = g_mods_root / rel_fs;
    std::error_code ec;
    if (std::filesystem::exists(mod_candidate, ec) &&
        std::filesystem::is_regular_file(mod_candidate, ec)) {
        std::cout << "[VFS][MOD] Carregando override da pasta mods/: "
                  << mod_candidate.generic_string()
                  << " (requisitado: " << relative_path << ")\n";
        return mod_candidate.string();
    }

    const std::filesystem::path asset_candidate = g_assets_root / rel_fs;
    return asset_candidate.string();
}

bool vfs_file_exists(const std::string& relative_path) {
    const std::string normalized = vfs_normalize_relative_path(relative_path);
    const std::filesystem::path rel_fs(normalized);

    std::error_code ec;
    if (std::filesystem::is_regular_file(g_mods_root / rel_fs, ec)) {
        return true;
    }
    return std::filesystem::is_regular_file(g_assets_root / rel_fs, ec);
}

} // namespace ab_runtime
