#pragma once

#include <atomic>
#include <filesystem>
#include <string>

namespace ab_launcher {

struct InstallProgress {
    bool running = false;
    bool finished = false;
    bool success = false;
    float progress = 0.0f; // 0.0 .. 1.0
    std::string stage_text;
    std::string error_text;
};

/// Verifica se o jogo já está instalado dentro do diretório self-contained do launcher.
bool is_game_installed(const std::filesystem::path& launcher_root);

/// Inicia a instalação completa em background (extração ISO -> PS2Recomp -> build/deploy -> limpeza).
void start_installation_async(const std::filesystem::path& launcher_root,
                              const std::filesystem::path& iso_path);

/// Retorna snapshot thread-safe do progresso atual da instalação.
InstallProgress get_install_progress();

/// Cancela e aguarda a thread de instalação no encerramento do launcher.
void shutdown_installer();

/// Inicia AlteredBeastPC.exe silenciosamente (sem console) com PS2X_GS_GPU=1.
bool launch_installed_game(const std::filesystem::path& launcher_root, std::string& out_error);

} // namespace ab_launcher
