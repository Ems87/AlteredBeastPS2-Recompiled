#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace ab_launcher {

struct IsoValidationResult {
    bool valid = false;
    std::string serial;
    std::string error;
    uint64_t total_bytes = 0;
    size_t file_count = 0;
};

using IsoProgressCallback = std::function<void(uint64_t done_bytes, uint64_t total_bytes, const std::string& current_file)>;

/// Valida se o arquivo .iso contém Altered Beast Europe (SLES_530.24).
IsoValidationResult validate_altered_beast_iso(const std::filesystem::path& iso_path);

/// Extrai todos os arquivos da imagem ISO9660 para dest_game_dir e copia o ELF para dest_elf_dir.
bool extract_altered_beast_iso(const std::filesystem::path& iso_path,
                               const std::filesystem::path& dest_game_dir,
                               const std::filesystem::path& dest_elf_dir,
                               const IsoProgressCallback& on_progress,
                               const std::atomic<bool>& cancel_flag,
                               std::string& out_error);

} // namespace ab_launcher
