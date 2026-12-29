#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace ab_runtime {

enum class ModKind : int {
    HdTextures = 0,
    HdCutscenes = 1
};

struct ModInstallStatus {
    bool running = false;
    bool has_result = false;
    bool success = false;
    ModKind kind = ModKind::HdTextures;
    size_t files_copied = 0;
    size_t files_total = 0;
    size_t files_skipped = 0;
    std::string destination_path;
    std::string message;
};

/// Retorna a pasta de destino local do mod (<recomp_root>/mods/replacements ou <recomp_root>/mods/videos).
std::filesystem::path get_mod_destination_dir(ModKind kind);

/// Verifica se o mod já possui arquivos válidos instalados em mods/.
bool is_mod_installed(ModKind kind);

/// Abre o seletor nativo de pastas do Windows/SO para o usuário escolher a pasta de origem do mod.
bool browse_mod_source_folder(ModKind kind, int lang, std::string& out_folder);

/// Valida a pasta de origem e inicia a cópia assíncrona em background para mods/.
/// Retorna false imediatamente se a pasta for inválida (preenchendo a mensagem de erro no status).
bool start_mod_install_async(ModKind kind, const std::string& source_folder, int lang);

/// Retorna o snapshot thread-safe do progresso/resultado da instalação atual.
ModInstallStatus get_mod_install_status();

/// Retorna true uma única vez quando uma instalação em background é concluída.
bool consume_mod_install_finished(ModInstallStatus& out_status);

/// Aguarda com segurança qualquer thread de instalação ativa durante o encerramento.
void shutdown_mod_installer();

} // namespace ab_runtime
