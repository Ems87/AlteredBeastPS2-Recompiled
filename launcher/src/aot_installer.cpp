#include "aot_installer.h"
#include "iso_extractor.h"

#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace ab_launcher {

namespace {

namespace fs = std::filesystem;

std::mutex g_mtx;
InstallProgress g_prog{};
std::atomic<bool> g_cancel{false};
std::thread g_worker;

void set_progress(float p, const std::string& text) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_prog.progress = p;
    g_prog.stage_text = text;
}

void finish_install(bool ok, const std::string& stage, const std::string& err) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_prog.running = false;
    g_prog.finished = true;
    g_prog.success = ok;
    g_prog.progress = ok ? 1.0f : g_prog.progress;
    g_prog.stage_text = stage;
    g_prog.error_text = err;
}

#if defined(_WIN32)
// Executa processo filho 100% silencioso (CREATE_NO_WINDOW) redirecionando stdout/stderr para install.log
bool run_silent_process(const std::wstring& cmd_line,
                        const fs::path& work_dir,
                        std::ofstream& log_file,
                        DWORD& out_exit_code) {
    out_exit_code = 1;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE h_read = nullptr;
    HANDLE h_write = nullptr;
    if (!CreatePipe(&h_read, &h_write, &sa, 0)) {
        return false;
    }
    SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = h_write;
    si.hStdError = h_write;

    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmd_line;
    const BOOL created = CreateProcessW(
        nullptr,
        mutable_cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        work_dir.wstring().c_str(),
        &si,
        &pi);

    CloseHandle(h_write);
    if (!created) {
        CloseHandle(h_read);
        return false;
    }

    char buf[4096];
    DWORD read_bytes = 0;
    while (ReadFile(h_read, buf, sizeof(buf) - 1, &read_bytes, nullptr) && read_bytes > 0) {
        buf[read_bytes] = '\0';
        log_file << buf;
        log_file.flush();
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &out_exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(h_read);
    return (out_exit_code == 0);
}
#endif

void copy_runtime_dlls(const fs::path& src_dir, const fs::path& dst_dir, std::ofstream& log) {
    std::error_code ec;
    if (!fs::is_directory(src_dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(src_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = entry.path().extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".dll") {
            const fs::path target = dst_dir / entry.path().filename();
            fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing, ec);
            if (!ec) {
                log << "[DEPLOY] DLL copiada: " << entry.path().filename().string() << "\n";
            }
            ec.clear();
        }
    }
}

void install_worker_fn(fs::path root, fs::path iso_path) {
    std::error_code ec;
    const fs::path game_dir = root / "game";
    const fs::path mods_rep = root / "mods" / "replacements";
    const fs::path mods_vid = root / "mods" / "videos";
    const fs::path saves_dir = root / "saves";
    const fs::path logs_dir = root / "data" / "logs";
    const fs::path build_temp = root / "build_temp";
    const fs::path temp_elf = build_temp / "iso_elf";
    const fs::path temp_gen = build_temp / "generated";

    fs::create_directories(game_dir, ec);
    fs::create_directories(mods_rep, ec);
    fs::create_directories(mods_vid, ec);
    fs::create_directories(saves_dir, ec);
    fs::create_directories(logs_dir, ec);
    fs::create_directories(temp_elf, ec);
    fs::create_directories(temp_gen, ec);

    std::ofstream log(logs_dir / "install.log", std::ios::trunc);
    log << "=== Altered Beast (SLES-53024) Self-Contained Installation ===\n";
    log << "Launcher Root: " << root.string() << "\n";
    log << "ISO Source   : " << iso_path.string() << "\n\n";
    log.flush();

    // 1. Validação + Extração ISO9660 (0% -> 50%)
    set_progress(0.03f, "Validating European disc image (SLES-53024)...");
    const IsoValidationResult val = validate_altered_beast_iso(iso_path);
    if (!val.valid) {
        log << "[ERROR] " << val.error << "\n";
        finish_install(false, "Validation failed.", val.error);
        return;
    }
    log << "[ISO] Validated " << val.serial << " (" << val.file_count << " files, "
        << (val.total_bytes / (1024ull * 1024ull)) << " MB)\n";

    std::string err;
    const bool extracted = extract_altered_beast_iso(
        iso_path,
        game_dir,
        temp_elf,
        [&](uint64_t done, uint64_t total, const std::string& fname) {
            const float frac = (total > 0) ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 1.0f;
            set_progress(0.05f + frac * 0.45f, "Extracting assets: " + fname);
        },
        g_cancel,
        err);

    if (!extracted) {
        log << "[ERROR] Extraction failed: " << err << "\n";
        fs::remove_all(build_temp, ec);
        finish_install(false, "Extraction failed.", err);
        return;
    }
    log << "[ISO] Extraction completed into " << game_dir.string() << "\n";

    // 2. Recompilação estática local (PS2Recomp) se toolchain portátil estiver presente (50% -> 72%)
    set_progress(0.54f, "Preparing static recompilation...");
    const fs::path bundled_recomp = root / "tools" / "ps2recomp" / "ps2_recomp.exe";
    const fs::path bundled_recomp_cfg = root / "tools" / "ps2recomp" / "config.toml";
#if defined(_WIN32)
    if (fs::is_regular_file(bundled_recomp, ec) && fs::is_regular_file(bundled_recomp_cfg, ec)) {
        set_progress(0.58f, "Running PS2Recomp static recompiler...");
        DWORD exit_code = 0;
        const std::wstring cmd = L"\"" + bundled_recomp.wstring() + L"\" \"" + bundled_recomp_cfg.wstring() + L"\"";
        log << "[RECOMP] Running bundled PS2Recomp...\n";
        if (!run_silent_process(cmd, root, log, exit_code)) {
            log << "[ERROR] PS2Recomp exited with code " << exit_code << "\n";
            fs::remove_all(build_temp, ec);
            finish_install(false, "Recompilation failed.", "PS2Recomp failed (see data/logs/install.log).");
            return;
        }
    } else {
        log << "[RECOMP] Using pre-recompiled native AOT module.\n";
    }
#endif

    // 3. Compilação / Deploy silencioso de AlteredBeastPC.exe dentro de <launcher_root>/ (72% -> 94%)
    set_progress(0.75f, "Building & deploying AlteredBeastPC.exe...");
    const fs::path bin_exe = root / "bin" / "AlteredBeastPC.exe";
    const fs::path target_exe = fs::is_regular_file(bin_exe, ec) ? bin_exe : (root / "AlteredBeastPC.exe");

    const fs::path portable_cmake = root / "tools" / "cmake" / "bin" / "cmake.exe";
    const fs::path portable_ninja = root / "tools" / "ninja" / "ninja.exe";
    const fs::path bundled_runtime_exe = root / "tools" / "runtime" / "AlteredBeastPC.exe";
    const fs::path parent_root = root.parent_path();
    const fs::path dev_release_exe = parent_root / "build" / "Release" / "AlteredBeastPC.exe";

#if defined(_WIN32)
    if (!fs::is_regular_file(target_exe, ec)) {
        if (fs::is_regular_file(portable_cmake, ec) && fs::is_regular_file(portable_ninja, ec) &&
            fs::is_regular_file(root / "CMakeLists.txt", ec)) {
            DWORD rc = 0;
            const std::wstring cfg_cmd =
                L"\"" + portable_cmake.wstring() + L"\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=\"" +
                portable_ninja.wstring() + L"\" -S \"" + root.wstring() + L"\" -B \"" + (build_temp / "cmake_build").wstring() + L"\"";
            const std::wstring bld_cmd =
                L"\"" + portable_cmake.wstring() + L"\" --build \"" + (build_temp / "cmake_build").wstring() + L"\" --target AlteredBeastPC";
            log << "[BUILD] Running portable CMake + Ninja...\n";
            if (!run_silent_process(cfg_cmd, root, log, rc) || !run_silent_process(bld_cmd, root, log, rc)) {
                log << "[ERROR] Portable build failed (see install.log).\n";
                fs::remove_all(build_temp, ec);
                finish_install(false, "Build failed.", "Compilation failed (see data/logs/install.log).");
                return;
            }
            const fs::path built_exe = build_temp / "cmake_build" / "AlteredBeastPC.exe";
            if (fs::is_regular_file(built_exe, ec)) {
                fs::copy_file(built_exe, target_exe, fs::copy_options::overwrite_existing, ec);
                copy_runtime_dlls(build_temp / "cmake_build", root, log);
            }
        } else if (fs::is_regular_file(bundled_runtime_exe, ec)) {
            log << "[DEPLOY] Deploying bundled self-contained runtime from tools/runtime/...\n";
            fs::copy_file(bundled_runtime_exe, target_exe, fs::copy_options::overwrite_existing, ec);
            copy_runtime_dlls(bundled_runtime_exe.parent_path(), root, log);
        } else if (fs::is_regular_file(dev_release_exe, ec)) {
            log << "[DEPLOY] Deploying native Release build from workspace: " << dev_release_exe.string() << "\n";
            fs::copy_file(dev_release_exe, target_exe, fs::copy_options::overwrite_existing, ec);
            copy_runtime_dlls(dev_release_exe.parent_path(), root, log);
        } else {
            // Tenta compilar via Visual Studio CMake no repositório pai se presente
            const fs::path vs_cmake = "C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe";
            if (fs::is_regular_file(vs_cmake, ec) && fs::is_directory(parent_root / "build", ec)) {
                DWORD rc = 0;
                const std::wstring bld_cmd =
                    L"\"" + vs_cmake.wstring() + L"\" --build \"" + (parent_root / "build").wstring() +
                    L"\" --config Release --target AlteredBeastPC -j 8";
                log << "[BUILD] Building Release AlteredBeastPC via MSVC CMake...\n";
                if (run_silent_process(bld_cmd, parent_root, log, rc) && fs::is_regular_file(dev_release_exe, ec)) {
                    fs::copy_file(dev_release_exe, target_exe, fs::copy_options::overwrite_existing, ec);
                    copy_runtime_dlls(dev_release_exe.parent_path(), root, log);
                }
            }
        }
    } else {
        log << "[DEPLOY] AlteredBeastPC.exe already present in launcher root.\n";
    }
#endif

    // 4. Limpeza automática de build_temp/ (94% -> 100%)
    set_progress(0.95f, "Cleaning up temporary files...");
    fs::remove_all(build_temp, ec);
    log << "[CLEANUP] Temporary workspace build_temp/ removed.\n";

    if (!fs::is_regular_file(target_exe, ec)) {
        log << "[ERROR] AlteredBeastPC.exe was not produced.\n";
        finish_install(false, "Executable missing.", "AlteredBeastPC.exe could not be built or located (check data/logs/install.log).");
        return;
    }

    log << "=== Installation completed successfully! ===\n";
    finish_install(true, "Ready to play.", "");
}

} // namespace

bool is_game_installed(const fs::path& launcher_root) {
    std::error_code ec;
    const bool has_exe = fs::is_regular_file(launcher_root / "bin" / "AlteredBeastPC.exe", ec) ||
                         fs::is_regular_file(launcher_root / "AlteredBeastPC.exe", ec);
    return has_exe && fs::is_regular_file(launcher_root / "game" / "SLES_530.24", ec);
}

void start_installation_async(const fs::path& launcher_root, const fs::path& iso_path) {
    if (g_worker.joinable()) {
        g_worker.join();
    }
    g_cancel.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_prog = InstallProgress{};
        g_prog.running = true;
        g_prog.progress = 0.01f;
        g_prog.stage_text = "Starting installation...";
    }
    g_worker = std::thread(install_worker_fn, launcher_root, iso_path);
}

InstallProgress get_install_progress() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_prog;
}

void shutdown_installer() {
    g_cancel.store(true, std::memory_order_release);
    if (g_worker.joinable()) {
        g_worker.join();
    }
}

bool launch_installed_game(const fs::path& launcher_root, std::string& out_error) {
#if defined(_WIN32)
    std::error_code ec;
    fs::path exe = launcher_root / "bin" / "AlteredBeastPC.exe";
    if (!fs::is_regular_file(exe, ec)) {
        exe = launcher_root / "AlteredBeastPC.exe";
    }
    if (!fs::is_regular_file(exe, ec)) {
        out_error = "AlteredBeastPC.exe not found. Please run INSTALL first.";
        return false;
    }

    SetEnvironmentVariableW(L"PS2X_GS_GPU", L"1");

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\" --no-dev-console";
    const BOOL ok = CreateProcessW(
        exe.wstring().c_str(),
        cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        launcher_root.wstring().c_str(),
        &si,
        &pi);
    if (!ok) {
        out_error = "Failed to launch AlteredBeastPC.exe (Win32 error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    (void)launcher_root;
    out_error = "Unsupported platform.";
    return false;
#endif
}

} // namespace ab_launcher
