#include "mod_installer.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shobjidl.h>
#endif

namespace ab_runtime {

namespace {

namespace fs = std::filesystem;

std::mutex g_mod_mutex;
ModInstallStatus g_mod_status{};
bool g_mod_just_finished = false;
std::thread g_mod_worker;

inline const char* tr_mod(int lang, const char* pt, const char* en, const char* es) {
    switch (lang) {
        case 1: return en;
        case 2: return es;
        default: return pt;
    }
}

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool is_supported_mod_file(ModKind kind, const fs::path& p) {
    const std::string ext = to_lower_ascii(p.extension().string());
    if (kind == ModKind::HdTextures) {
        return ext == ".png" || ext == ".dds" || ext == ".tga" || ext == ".bmp" || ext == ".jpg" || ext == ".jpeg";
    }
    return ext == ".mp4" || ext == ".mkv" || ext == ".webm" || ext == ".avi" || ext == ".sfd";
}

void join_worker_if_finished() {
    if (g_mod_worker.joinable()) {
        bool running = false;
        {
            std::lock_guard<std::mutex> lock(g_mod_mutex);
            running = g_mod_status.running;
        }
        if (!running) {
            g_mod_worker.join();
        }
    }
}

void set_immediate_error(ModKind kind, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_mod_mutex);
    g_mod_status.running = false;
    g_mod_status.has_result = true;
    g_mod_status.success = false;
    g_mod_status.kind = kind;
    g_mod_status.files_copied = 0;
    g_mod_status.files_total = 0;
    g_mod_status.files_skipped = 0;
    g_mod_status.destination_path = get_mod_destination_dir(kind).string();
    g_mod_status.message = msg;
    g_mod_just_finished = false;
}

} // namespace

fs::path get_mod_destination_dir(ModKind kind) {
    const fs::path base = fs::path("mods");
    if (kind == ModKind::HdTextures) {
        return base / "replacements";
    }
    return base / "videos";
}

bool is_mod_installed(ModKind kind) {
    const fs::path dst = get_mod_destination_dir(kind);
    std::error_code ec;
    if (!fs::exists(dst, ec) || !fs::is_directory(dst, ec)) {
        return false;
    }
    for (const auto& entry : fs::recursive_directory_iterator(dst, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code fec;
        if (entry.is_regular_file(fec) && is_supported_mod_file(kind, entry.path())) {
            return true;
        }
    }
    return false;
}

bool browse_mod_source_folder(ModKind kind, int lang, std::string& out_folder) {
#if defined(_WIN32)
    const HRESULT hr_init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(hr_init);

    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                  IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
    bool picked = false;
    if (SUCCEEDED(hr) && dialog != nullptr) {
        DWORD opts = 0;
        if (SUCCEEDED(dialog->GetOptions(&opts))) {
            dialog->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }

        const wchar_t* title = L"Select Mod Folder";
        if (kind == ModKind::HdTextures) {
            title = (lang == 1) ? L"Select the 'replacements' folder (HD Texture Packs)"
                  : (lang == 2) ? L"Seleccionar la carpeta 'replacements' (Texturas HD)"
                                : L"Selecionar a pasta 'replacements' (Texturas HD)";
        } else {
            title = (lang == 1) ? L"Select the 'videos' folder (HD Cutscenes)"
                  : (lang == 2) ? L"Seleccionar la carpeta 'videos' (Escenas HD)"
                                : L"Selecionar a pasta 'videos' (Cutscenes HD)";
        }
        dialog->SetTitle(title);

        if (SUCCEEDED(dialog->Show(nullptr))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
                PWSTR path_w = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path_w)) && path_w != nullptr) {
                    const int len = WideCharToMultiByte(CP_UTF8, 0, path_w, -1, nullptr, 0, nullptr, nullptr);
                    if (len > 1) {
                        std::string utf8(static_cast<size_t>(len - 1), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, path_w, -1, utf8.data(), len, nullptr, nullptr);
                        out_folder = std::move(utf8);
                        picked = true;
                    }
                    CoTaskMemFree(path_w);
                }
                item->Release();
            }
        }
        dialog->Release();
    }

    if (need_uninit) {
        CoUninitialize();
    }
    return picked;
#else
    (void)kind;
    (void)lang;
    (void)out_folder;
    return false;
#endif
}

bool start_mod_install_async(ModKind kind, const std::string& source_folder, int lang) {
    join_worker_if_finished();
    {
        std::lock_guard<std::mutex> lock(g_mod_mutex);
        if (g_mod_status.running) {
            return false;
        }
    }

    const fs::path src = fs::u8path(source_folder);
    std::error_code ec;
    if (source_folder.empty() || !fs::exists(src, ec) || !fs::is_directory(src, ec)) {
        set_immediate_error(kind, tr_mod(lang,
            "ERRO: A pasta selecionada nao existe ou nao e valida.",
            "ERROR: The selected folder does not exist or is invalid.",
            "ERROR: La carpeta seleccionada no existe o no es valida."));
        return false;
    }

    // Garante criação da pasta base mods/ e destino
    const fs::path dst = get_mod_destination_dir(kind);
    fs::create_directories(dst, ec);
    if (ec) {
        set_immediate_error(kind, std::string(tr_mod(lang,
            "ERRO ao criar pasta de destino mods/: ",
            "ERROR creating destination folder mods/: ",
            "ERROR al crear la carpeta de destino mods/: ")) + ec.message());
        return false;
    }

    // Impede copiar a pasta de destino sobre ela mesma
    std::error_code eq_ec;
    if (fs::equivalent(src, dst, eq_ec) && !eq_ec) {
        set_immediate_error(kind, tr_mod(lang,
            "ERRO: A pasta de origem ja e a pasta de destino em mods/.",
            "ERROR: Source folder is already the destination folder inside mods/.",
            "ERROR: La carpeta de origen ya es la carpeta de destino en mods/."));
        return false;
    }

    // Valida nome da pasta e coleta arquivos suportados
    const std::string folder_name = to_lower_ascii(src.filename().string());
    const bool expected_name = (kind == ModKind::HdTextures)
        ? (folder_name == "replacements")
        : (folder_name == "videos");

    std::vector<fs::path> files_to_copy;
    size_t supported_count = 0;
    for (const auto& entry : fs::recursive_directory_iterator(src, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        std::error_code fec;
        if (!entry.is_regular_file(fec)) continue;
        if (is_supported_mod_file(kind, entry.path())) {
            ++supported_count;
            files_to_copy.push_back(entry.path());
        } else if (expected_name) {
            // Se o usuário selecionou exatamente a pasta 'replacements' ou 'videos',
            // preserva arquivos auxiliares (ex.: .ini, .txt, .json) dentro dela também.
            files_to_copy.push_back(entry.path());
        }
    }

    if (supported_count == 0) {
        if (kind == ModKind::HdTextures) {
            set_immediate_error(kind, tr_mod(lang,
                "ERRO: Nenhum arquivo de textura HD (.png, .dds) encontrado na pasta selecionada. Selecione a pasta 'replacements'.",
                "ERROR: No HD texture files (.png, .dds) found in the selected folder. Please select the 'replacements' folder.",
                "ERROR: No se encontraron texturas HD (.png, .dds) en la carpeta seleccionada. Seleccione la carpeta 'replacements'."));
        } else {
            set_immediate_error(kind, tr_mod(lang,
                "ERRO: Nenhum arquivo de video HD (.mp4) encontrado na pasta selecionada. Selecione a pasta 'videos'.",
                "ERROR: No HD video files (.mp4) found in the selected folder. Please select the 'videos' folder.",
                "ERROR: No se encontraron videos HD (.mp4) en la carpeta seleccionada. Seleccione la carpeta 'videos'."));
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_mod_mutex);
        g_mod_status = ModInstallStatus{};
        g_mod_status.running = true;
        g_mod_status.has_result = true;
        g_mod_status.success = false;
        g_mod_status.kind = kind;
        g_mod_status.files_copied = 0;
        g_mod_status.files_total = files_to_copy.size();
        g_mod_status.files_skipped = 0;
        g_mod_status.destination_path = dst.string();
        g_mod_status.message = (kind == ModKind::HdTextures)
            ? tr_mod(lang, "Instalando HD Texture Pack em mods/replacements/...",
                           "Installing HD Texture Pack to mods/replacements/...",
                           "Instalando paquete de texturas HD en mods/replacements/...")
            : tr_mod(lang, "Instalando HD Cutscenes em mods/videos/...",
                           "Installing HD Cutscenes to mods/videos/...",
                           "Instalando escenas HD en mods/videos/...");
        g_mod_just_finished = false;
    }

    g_mod_worker = std::thread([kind, src, dst, lang, files = std::move(files_to_copy)]() {
        size_t copied = 0;
        size_t skipped = 0;
        for (const fs::path& f : files) {
            std::error_code lec;
            const fs::path rel = fs::relative(f, src, lec);
            if (lec || rel.empty()) {
                ++skipped;
                continue;
            }
            const fs::path target = dst / rel;
            fs::create_directories(target.parent_path(), lec);
            if (lec) {
                ++skipped;
                continue;
            }
            if (fs::copy_file(f, target, fs::copy_options::overwrite_existing, lec) && !lec) {
                ++copied;
            } else {
                ++skipped;
            }
            {
                std::lock_guard<std::mutex> lock(g_mod_mutex);
                g_mod_status.files_copied = copied;
                g_mod_status.files_skipped = skipped;
            }
        }

        std::ostringstream oss;
        const bool ok = (copied > 0);
        if (ok) {
            if (kind == ModKind::HdTextures) {
                oss << tr_mod(lang,
                    "HD Texture Pack instalado com sucesso em mods/replacements/ (",
                    "HD Texture Pack successfully installed to mods/replacements/ (",
                    "Paquete de texturas HD instalado correctamente en mods/replacements/ (")
                    << copied << tr_mod(lang, " arquivos copiados).", " files copied).", " archivos copiados).");
            } else {
                oss << tr_mod(lang,
                    "HD Cutscenes instalado com sucesso em mods/videos/ (",
                    "HD Cutscenes successfully installed to mods/videos/ (",
                    "Escenas HD instaladas correctamente en mods/videos/ (")
                    << copied << tr_mod(lang, " arquivos copiados).", " files copied).", " archivos copiados).");
            }
        } else {
            oss << tr_mod(lang,
                "ERRO: Falha ao copiar arquivos do mod para mods/.",
                "ERROR: Failed to copy mod files to mods/.",
                "ERROR: Fallo al copiar los archivos del mod a mods/.");
        }

        std::lock_guard<std::mutex> lock(g_mod_mutex);
        g_mod_status.running = false;
        g_mod_status.has_result = true;
        g_mod_status.success = ok;
        g_mod_status.files_copied = copied;
        g_mod_status.files_skipped = skipped;
        g_mod_status.message = oss.str();
        g_mod_just_finished = true;
    });

    return true;
}

ModInstallStatus get_mod_install_status() {
    std::lock_guard<std::mutex> lock(g_mod_mutex);
    return g_mod_status;
}

bool consume_mod_install_finished(ModInstallStatus& out_status) {
    std::lock_guard<std::mutex> lock(g_mod_mutex);
    if (!g_mod_just_finished) {
        return false;
    }
    g_mod_just_finished = false;
    out_status = g_mod_status;
    return true;
}

void shutdown_mod_installer() {
    if (g_mod_worker.joinable()) {
        g_mod_worker.join();
    }
}

} // namespace ab_runtime
