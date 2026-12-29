/**
 * Ponto de entrada nativo de PC para Altered Beast (Europe) [PS2 / SLES_530.24].
 *
 * Responsabilidades:
 * - Carregar/gerar config.ini com configurações de vídeo e região (PAL 50Hz / 60Hz).
 * - Inicializar SDL2 GameController + Haptic (DualSense, DualShock 4, Xbox).
 * - Inicializar o VFS com suporte a override de traduções/mods em mods/.
 * - Quando compilado com src/generated/ + ps2_runtime, executar o jogo recompilado
 *   (data/SLES_530.24) com os hooks de input, VFS e vídeo integrados.
 */

#include "runtime/input_sdl2.h"
#include "runtime/ps2_bridge.h"
#include "runtime/vfs_mods.h"
#include "runtime/video_config.h"
#include "iso_extractor.h"

#include <SDL.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

#if defined(ALTERED_BEAST_HAS_GENERATED_CODE) && ALTERED_BEAST_HAS_GENERATED_CODE && !defined(AB_RELEASE_NO_DEV_CONSOLE)
extern void ps2xSetDevConsoleEnabled(bool enabled);
#endif

namespace {

bool has_arg(int argc, char* argv[], const std::string& flag) {
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr && flag == argv[i]) {
            return true;
        }
    }
    return false;
}

std::string get_arg_value(int argc, char* argv[], const std::string& flag, const std::string& fallback) {
    const std::string prefix = flag + "=";
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) continue;
        const std::string cur(argv[i]);
        if (cur == flag && i + 1 < argc && argv[i + 1] != nullptr) {
            return argv[i + 1];
        }
        if (cur.size() > prefix.size() && cur.compare(0, prefix.size(), prefix) == 0) {
            return cur.substr(prefix.size());
        }
    }
    return fallback;
}

std::filesystem::path resolve_recomp_data_dir(int argc, char* argv[]) {
    namespace fs = std::filesystem;
    std::string arg_data = get_arg_value(argc, argv, "--data", "");
    if (!arg_data.empty()) {
        return fs::path(arg_data);
    }
    const char* env_data = std::getenv("RECOMPLAUNCHER_DATA");
    if (env_data != nullptr && env_data[0] != '\0') {
        return fs::path(env_data);
    }
    return {};
}

bool has_extracted_game(const std::filesystem::path& game_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_regular_file(game_dir / "SLES_530.24", ec)) {
        return false;
    }
    for (const auto& entry : fs::directory_iterator(game_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = entry.path().extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".afs") {
            return true;
        }
    }
    return false;
}

void attach_cli_streams_if_needed() {
#if defined(_WIN32)
    auto bind_std_handle = [](DWORD std_id, FILE* stream) -> bool {
        HANDLE h = GetStdHandle(std_id);
        if (h == nullptr || h == INVALID_HANDLE_VALUE) return false;
        if (_fileno(stream) >= 0) {
            std::setvbuf(stream, nullptr, _IONBF, 0);
            return true;
        }
        FILE* dummy = nullptr;
        if (freopen_s(&dummy, "NUL", "w", stream) != 0 || dummy == nullptr) return false;
        int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_TEXT);
        if (fd < 0) return false;
        _dup2(fd, _fileno(stream));
        std::setvbuf(stream, nullptr, _IONBF, 0);
        return true;
    };

    const bool out_ok = bind_std_handle(STD_OUTPUT_HANDLE, stdout);
    const bool err_ok = bind_std_handle(STD_ERROR_HANDLE, stderr);
    if (!out_ok && !err_ok) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* dummy_out = nullptr;
            FILE* dummy_err = nullptr;
            if (freopen_s(&dummy_out, "CONOUT$", "w", stdout) == 0 && dummy_out != nullptr) {
                std::setvbuf(stdout, nullptr, _IONBF, 0);
            }
            if (freopen_s(&dummy_err, "CONOUT$", "w", stderr) == 0 && dummy_err != nullptr) {
                std::setvbuf(stderr, nullptr, _IONBF, 0);
            }
        }
    }
    SetConsoleOutputCP(CP_UTF8);
#else
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
}

int run_prepare_mode(int argc, char* argv[], const char* argv0) {
    namespace fs = std::filesystem;
    attach_cli_streams_if_needed();

    std::error_code ec;
    fs::path data_dir = resolve_recomp_data_dir(argc, argv);
    if (data_dir.empty()) {
        if (argv0 != nullptr && argv0[0] != '\0') {
            data_dir = fs::absolute(fs::path(argv0), ec).parent_path();
        } else {
            data_dir = fs::current_path(ec);
        }
    }

    fs::create_directories(data_dir, ec);
    const fs::path game_dir = data_dir / "game";
    const fs::path tmp_dir = data_dir / "game_prepare_tmp";
    const fs::path saves_dir = data_dir / "saves";
    const fs::path mods_dir = data_dir / "mods";

    // Limpa restos de uma execução anterior cancelada pelo usuário
    if (fs::exists(tmp_dir, ec)) {
        fs::remove_all(tmp_dir, ec);
        ec.clear();
    }

    // Se o jogo já está extraído em {data}/game, encerra imediatamente sem exigir a ISO novamente
    if (has_extracted_game(game_dir)) {
        fs::create_directories(saves_dir, ec);
        fs::create_directories(mods_dir, ec);
        std::cout << "progress 1 Already built\n" << std::flush;
        return 0;
    }

    const std::string iso_arg = get_arg_value(argc, argv, "--game", "");
    if (iso_arg.empty()) {
        std::cout << "wrong-input game Missing PS2 ISO image. Please select Altered Beast (Europe, SLES-53024).\n" << std::flush;
        return 1;
    }

    const fs::path iso_path(iso_arg);
    if (!fs::is_regular_file(iso_path, ec)) {
        std::cout << "wrong-input game Disc image file was not found.\n" << std::flush;
        return 1;
    }

    std::cout << "progress 0.02 Validating PS2 disc image...\n" << std::flush;
    const ab_launcher::IsoValidationResult val = ab_launcher::validate_altered_beast_iso(iso_path);
    if (!val.valid) {
        std::cout << "wrong-input game " << val.error << "\n" << std::flush;
        return 1;
    }

    fs::create_directories(tmp_dir, ec);
    if (ec) {
        std::cerr << "Failed to create temporary directory: " << ec.message() << "\n" << std::flush;
        return 1;
    }

    std::atomic<bool> cancel_flag{false};
    std::string extract_err;
    double last_reported = -1.0;
    auto on_progress = [&](uint64_t done_bytes, uint64_t total_bytes, const std::string& current_file) {
        const double frac = (total_bytes > 0)
            ? (0.05 + 0.90 * (static_cast<double>(done_bytes) / static_cast<double>(total_bytes)))
            : 0.50;
        if (frac - last_reported >= 0.02 || done_bytes >= total_bytes) {
            last_reported = frac;
            std::cout << "progress " << std::fixed << std::setprecision(2) << frac
                      << " Extracting " << current_file << "\n" << std::flush;
        }
    };

    if (!ab_launcher::extract_altered_beast_iso(iso_path, tmp_dir, tmp_dir, on_progress, cancel_flag, extract_err)) {
        fs::remove_all(tmp_dir, ec);
        std::cerr << "ISO extraction failed: " << extract_err << "\n" << std::flush;
        return 1;
    }

    if (fs::exists(game_dir, ec)) {
        fs::remove_all(game_dir, ec);
        ec.clear();
    }
    fs::rename(tmp_dir, game_dir, ec);
    if (ec) {
        // Fallback se rename falhar por qualquer motivo
        ec.clear();
        fs::create_directories(game_dir, ec);
        fs::copy(tmp_dir, game_dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        fs::remove_all(tmp_dir, ec);
    }

    fs::create_directories(saves_dir, ec);
    fs::create_directories(mods_dir, ec);

    if (!has_extracted_game(game_dir)) {
        std::cerr << "Extraction finished, but SLES_530.24 was not found in " << game_dir.string() << "\n" << std::flush;
        return 1;
    }

    std::cout << "progress 1 Extraction complete\n" << std::flush;
    return 0;
}

std::string locate_default_elf(const char* argv0) {
    namespace fs = std::filesystem;
    std::error_code ec;

    // 1. Layout self-contained / RecompLauncher ({data}/game/SLES_530.24 ou <exe_dir>/game/SLES_530.24)
    const fs::path cwd_game = fs::path("game") / "SLES_530.24";
    if (fs::is_regular_file(cwd_game, ec)) {
        return fs::absolute(cwd_game, ec).string();
    }
    if (argv0 != nullptr && argv0[0] != '\0') {
        const fs::path exe_dir = fs::absolute(fs::path(argv0), ec).parent_path();
        const fs::path self_contained = exe_dir / "game" / "SLES_530.24";
        if (fs::is_regular_file(self_contained, ec)) {
            return self_contained.string();
        }
    }

    // 2. Layout de desenvolvimento (data/SLES_530.24)
    const fs::path cwd_candidate = fs::path("data") / "SLES_530.24";
    if (fs::is_regular_file(cwd_candidate, ec)) {
        return cwd_candidate.string();
    }

    if (argv0 != nullptr && argv0[0] != '\0') {
        const fs::path exe_dir = fs::absolute(fs::path(argv0), ec).parent_path();
        const fs::path beside_exe = exe_dir / "data" / "SLES_530.24";
        if (fs::is_regular_file(beside_exe, ec)) {
            return beside_exe.string();
        }
        const fs::path root_from_build = exe_dir.parent_path().parent_path() / "data" / "SLES_530.24";
        if (fs::is_regular_file(root_from_build, ec)) {
            return root_from_build.string();
        }
    }

    return cwd_candidate.string();
}

void setup_self_contained_environment(const char* argv0, bool verify_only, bool disable_dev_console_arg, const std::filesystem::path& data_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path exe_dir = fs::current_path(ec);
    if (argv0 != nullptr && argv0[0] != '\0') {
        const fs::path p = fs::absolute(fs::path(argv0), ec).parent_path();
        if (!p.empty() && fs::exists(p, ec)) {
            exe_dir = p;
        }
    }

    // RecompLauncher: RECOMPLAUNCHER_DATA / --data vence sobre modo portátil
    if (!data_dir.empty()) {
        fs::create_directories(data_dir, ec);
        fs::create_directories(data_dir / "saves", ec);
        fs::create_directories(data_dir / "mods", ec);
        fs::current_path(data_dir, ec);
        ab_runtime::vfs_set_directories(data_dir / "mods", data_dir / "game");
    } else if (fs::is_directory(exe_dir / "game", ec)) {
        // Layout self-contained do Launcher: fixa o diretório de trabalho na raiz self-contained
        fs::current_path(exe_dir, ec);
        ab_runtime::vfs_set_directories(exe_dir / "mods", exe_dir / "game");
    } else if (fs::is_directory(exe_dir.parent_path() / "game", ec)) {
        // Layout organizado com executável e DLLs em bin/
        const fs::path root_dir = exe_dir.parent_path();
        fs::current_path(root_dir, ec);
        ab_runtime::vfs_set_directories(root_dir / "mods", root_dir / "game");
    }

    const bool under_recomplauncher = (std::getenv("RECOMPLAUNCHER") != nullptr);
#if defined(ALTERED_BEAST_HAS_GENERATED_CODE) && ALTERED_BEAST_HAS_GENERATED_CODE && !defined(AB_RELEASE_NO_DEV_CONSOLE)
    // Console (F2) desativado quando iniciado pelo Launcher (--no-dev-console) ou RecompLauncher.
    if (disable_dev_console_arg || under_recomplauncher) {
        ps2xSetDevConsoleEnabled(false);
    }
#else
    (void)disable_dev_console_arg;
    (void)under_recomplauncher;
#endif

#if defined(_WIN32)
    // Ativa o backend GPU D3D11 por padrão quando não especificado no ambiente
    if (std::getenv("PS2X_GS_GPU") == nullptr) {
        _putenv_s("PS2X_GS_GPU", "1");
    }

    if (verify_only) {
        attach_cli_streams_if_needed();
    } else {
        // Modo GUI sem console: redireciona stdout e stderr para logs/runtime.log (ou data/logs/runtime.log)
        const fs::path log_dir = !data_dir.empty()
            ? (data_dir / "logs")
            : (fs::current_path(ec) / "data" / "logs");
        fs::create_directories(log_dir, ec);
        const fs::path log_file = log_dir / "runtime.log";
        FILE* f_out = nullptr;
        FILE* f_err = nullptr;
        if (freopen_s(&f_out, log_file.string().c_str(), "w", stdout) == 0 && f_out != nullptr) {
            std::setvbuf(stdout, nullptr, _IONBF, 0);
            if (freopen_s(&f_err, "NUL", "w", stderr) == 0 && f_err != nullptr) {
                _dup2(_fileno(stdout), _fileno(stderr));
                std::setvbuf(stderr, nullptr, _IONBF, 0);
            }
        }
    }
#else
    (void)verify_only;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
}

void print_banner(const ab_runtime::VideoConfig& cfg) {
    std::cout << "====================================================================\n";
    std::cout << "  Altered Beast (Europe) [SLES_530.24] - Runtime Nativo de PC\n";
    std::cout << "====================================================================\n";
    std::cout << "[CONFIG] Resolucao : " << cfg.width << "x" << cfg.height
              << (cfg.fullscreen ? " (Fullscreen)" : " (Janela)") << "\n";
    std::cout << "[CONFIG] Aspecto   : " << (cfg.widescreen ? "16:9 Widescreen" : "4:3 Original")
              << "\n";
    std::cout << "[CONFIG] Regiao    : " << cfg.target_region_hz << "Hz ("
              << (cfg.target_region_hz == 50 ? "PAL Padrao" : "Modo 60Hz") << ")\n";
#if defined(ALTERED_BEAST_HAS_GENERATED_CODE) && ALTERED_BEAST_HAS_GENERATED_CODE
    std::cout << "[RECOMP] Codigo recompilado em src/generated/ : LINKADO (PS2Runtime ativo)\n";
#else
    std::cout << "[RECOMP] Codigo recompilado em src/generated/ : PENDENTE (modo runtime base)\n";
#endif
}

} // namespace

int main(int argc, char* argv[]) {
    if (has_arg(argc, argv, "--prepare")) {
        return run_prepare_mode(argc, argv, argc > 0 ? argv[0] : nullptr);
    }

    const bool verify_only = has_arg(argc, argv, "--verify");
    const bool disable_dev_console = has_arg(argc, argv, "--no-dev-console");
    const std::filesystem::path data_dir = resolve_recomp_data_dir(argc, argv);
    setup_self_contained_environment(argc > 0 ? argv[0] : nullptr, verify_only, disable_dev_console, data_dir);
    const std::string elf_path = get_arg_value(argc, argv, "--elf", locate_default_elf(argc > 0 ? argv[0] : nullptr));

    // 1. Carrega ou gera config.ini padrão
    const ab_runtime::VideoConfig video_cfg = ab_runtime::load_video_config("config.ini");
    print_banner(video_cfg);

    // 2. Valida resolução de arquivos via VFS (priorizando mods/ sobre data/assets/)
    const std::string resolved_syscnf = ab_runtime::resolve_game_file("cdrom0:\\SYSTEM.CNF;1");
    std::cout << "[VFS]   SYSTEM.CNF resolvido para: " << resolved_syscnf
              << (ab_runtime::vfs_file_exists("SYSTEM.CNF") ? " (encontrado)" : " (aguardando extracao da ISO)")
              << "\n";

    // 3. Inicializa SDL2 Input (DualSense, DualShock 4, Xbox)
    SDL_SetMainReady();

    if (!ab_runtime::init_sdl2_input()) {
        std::cerr << "[ERRO] Falha ao inicializar camada de controle SDL2.\n";
        return 1;
    }

    // Exercita a escrita do buffer DualShock 2 em memória (pronto para scePadRead)
    std::array<uint8_t, ab_runtime::kPS2PadBufferSize> pad_ram_buffer{};
    ab_runtime::poll_sdl2_input();
    ab_runtime::apply_ps2_pad_to_memory(pad_ram_buffer.data());

    std::cout << "[INPUT] Controle ativo: " << ab_runtime::get_active_controller_name() << "\n";
    std::cout << "[INPUT] Estado inicial do buffer libpad: status=0x"
              << std::hex << static_cast<int>(pad_ram_buffer[0])
              << " mode=0x" << static_cast<int>(pad_ram_buffer[1])
              << " buttons=0x" << ab_runtime::get_ps2_pad_state().buttons
              << std::dec << "\n";

#if defined(ALTERED_BEAST_HAS_GENERATED_CODE) && ALTERED_BEAST_HAS_GENERATED_CODE
    const int rc = ab_runtime::run_recompiled_game(elf_path, video_cfg, verify_only);
    ab_runtime::shutdown_sdl2_input();
    SDL_Quit();
    return rc;
#else
    if (verify_only) {
        std::cout << "[VERIFY] Auto-teste do runtime concluido com sucesso.\n";
        ab_runtime::shutdown_sdl2_input();
        SDL_Quit();
        return 0;
    }

    // Modo standalone sem código recompilado linkado: abre janela SDL2 de teste
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        std::cerr << "[ERRO] Falha ao inicializar SDL_INIT_VIDEO: " << SDL_GetError() << "\n";
        ab_runtime::shutdown_sdl2_input();
        SDL_Quit();
        return 1;
    }

    Uint32 window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
    if (video_cfg.fullscreen) {
        window_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }

    const std::string title =
        "Altered Beast (Europe) [SLES_530.24] - " +
        std::to_string(video_cfg.target_region_hz) + "Hz";

    SDL_Window* window = SDL_CreateWindow(
        title.c_str(),
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        video_cfg.width,
        video_cfg.height,
        window_flags
    );

    if (window == nullptr) {
        std::cerr << "[ERRO] Falha ao criar janela SDL2: " << SDL_GetError() << "\n";
        ab_runtime::shutdown_sdl2_input();
        SDL_Quit();
        return 1;
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC
    );
    if (renderer == nullptr) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }

    const double target_frame_ms = ab_runtime::get_target_frame_time_ms(video_cfg);
    bool running = true;

    std::cout << "[LOOP]  Janela aberta. Pressione ESC ou feche a janela para sair.\n";

    while (running) {
        const auto frame_start = std::chrono::steady_clock::now();

        SDL_Event event{};
        while (SDL_PollEvent(&event) != 0) {
            if (event.type == SDL_QUIT) {
                running = false;
            } else if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE) {
                running = false;
            } else {
                ab_runtime::handle_sdl2_input_event(event);
            }
        }

        ab_runtime::poll_sdl2_input();
        ab_runtime::apply_ps2_pad_to_memory(pad_ram_buffer.data());

        if (renderer != nullptr) {
            SDL_SetRenderDrawColor(renderer, 16, 20, 32, 255);
            SDL_RenderClear(renderer);
            SDL_RenderPresent(renderer);
        }

        const auto frame_end = std::chrono::steady_clock::now();
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(frame_end - frame_start).count();
        if (elapsed_ms < target_frame_ms) {
            const auto sleep_dur = std::chrono::duration<double, std::milli>(
                target_frame_ms - elapsed_ms
            );
            std::this_thread::sleep_for(sleep_dur);
        }
    }

    if (renderer != nullptr) {
        SDL_DestroyRenderer(renderer);
    }
    SDL_DestroyWindow(window);
    ab_runtime::shutdown_sdl2_input();
    SDL_Quit();
    return 0;
#endif
}
