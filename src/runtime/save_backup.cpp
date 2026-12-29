#include "save_backup.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shobjidl.h>
#endif

namespace ab_runtime {

namespace {

namespace fs = std::filesystem;

std::string to_lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool is_ps2_mc_image_ext(const fs::path& p) {
    const std::string ext = to_lower_str(p.extension().string());
    return ext == ".ps2" || ext == ".mcd" || ext == ".mcr";
}

/// Retorna a pasta real do Memory Card virtual usada pelo ps2_runtime:
/// - Layout self-contained do Launcher (existe game/SLES_530.24): ./saves
/// - Layout de desenvolvimento: ./data/mc0
fs::path resolve_active_mc_root() {
    std::error_code ec;
    if (fs::is_regular_file(fs::path("game") / "SLES_530.24", ec) ||
        fs::is_directory(fs::path("game"), ec)) {
        return fs::path("saves");
    }
    return fs::path("data") / "mc0";
}

std::string make_timestamp_folder_name() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::time_t(std::chrono::system_clock::to_time_t(now));
    std::tm tm_local{};
#if defined(_WIN32)
    localtime_s(&tm_local, &tt);
#else
    localtime_r(&tt, &tm_local);
#endif
    std::ostringstream oss;
    oss << "backup_" << std::put_time(&tm_local, "%Y-%m-%d_%H-%M-%S");
    return oss.str();
}

// ============================================================================
// Extrator nativo de imagens PS2 Memory Card FAT (.ps2 / .mcd / .mcr)
// Suporta cartões de 8 MB / 16 MB / 32 MB / 64 MB com ou sem ECC (16B/página).
// Extrai os diretórios de save (ex.: BESLES-53024/) para o Folder Memory Card.
// ============================================================================
struct Ps2McImage {
    std::vector<uint8_t> raw;
    uint32_t page_len = 512;
    uint32_t pages_per_cluster = 2;
    uint32_t raw_page_size = 528;
    uint32_t cluster_size = 1024;
    uint32_t clusters_per_card = 8192;
    uint32_t alloc_offset = 41;
    uint32_t rootdir_cluster = 0;
    uint32_t ifc_list[32]{};

    static uint16_t rd16(const uint8_t* p) {
        uint16_t v = 0;
        std::memcpy(&v, p, 2);
        return v;
    }
    static uint32_t rd32(const uint8_t* p) {
        uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    }

    bool load(const fs::path& file_path, std::string& err) {
        std::ifstream f(file_path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) {
            err = "Nao foi possivel abrir " + file_path.filename().string();
            return false;
        }
        const std::streamoff sz = f.tellg();
        if (sz < 512) {
            err = "Arquivo Memory Card muito pequeno: " + file_path.filename().string();
            return false;
        }
        raw.resize(static_cast<size_t>(sz));
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(raw.data()), sz)) {
            err = "Falha ao ler " + file_path.filename().string();
            return false;
        }

        // Verifica assinatura oficial "Sony PS2 Memory Card Format "
        static constexpr char kMagic[] = "Sony PS2 Memory Card Format ";
        if (std::memcmp(raw.data(), kMagic, 28) != 0) {
            err = "Assinatura PS2 Memory Card invalida em " + file_path.filename().string();
            return false;
        }

        page_len = rd16(raw.data() + 0x28);
        pages_per_cluster = rd16(raw.data() + 0x2A);
        clusters_per_card = rd32(raw.data() + 0x30);
        alloc_offset = rd32(raw.data() + 0x34);
        rootdir_cluster = rd32(raw.data() + 0x3C);
        for (int i = 0; i < 32; ++i) {
            ifc_list[i] = rd32(raw.data() + 0x50 + i * 4);
        }

        if (page_len == 0 || page_len > 4096 || pages_per_cluster == 0 || pages_per_cluster > 16 ||
            clusters_per_card == 0 || clusters_per_card > 262144) {
            err = "Superbloco invalido em " + file_path.filename().string();
            return false;
        }

        cluster_size = page_len * pages_per_cluster;
        const uint64_t total_pages = static_cast<uint64_t>(clusters_per_card) * pages_per_cluster;
        const uint32_t spare_len = (page_len / 128u) * 4u; // 16 bytes para pagina de 512B
        if (raw.size() >= total_pages * (page_len + spare_len)) {
            raw_page_size = page_len + spare_len;
        } else if (raw.size() >= total_pages * page_len) {
            raw_page_size = page_len;
        } else {
            err = "Tamanho inesperado para " + file_path.filename().string();
            return false;
        }
        return true;
    }

    bool read_abs_cluster(uint32_t abs_cluster, std::vector<uint8_t>& out) const {
        if (abs_cluster >= clusters_per_card) return false;
        out.resize(cluster_size);
        for (uint32_t p = 0; p < pages_per_cluster; ++p) {
            const uint64_t page_idx = static_cast<uint64_t>(abs_cluster) * pages_per_cluster + p;
            const uint64_t off = page_idx * raw_page_size;
            if (off + page_len > raw.size()) return false;
            std::memcpy(out.data() + static_cast<size_t>(p) * page_len, raw.data() + off, page_len);
        }
        return true;
    }

    bool read_fat_entry(uint32_t rel_cluster, uint32_t& out_entry) const {
        const uint32_t entries_per_cluster = cluster_size / 4u;
        if (entries_per_cluster == 0) return false;
        const uint32_t fat_offset = rel_cluster % entries_per_cluster;
        const uint32_t fat_cluster_idx = rel_cluster / entries_per_cluster;
        const uint32_t ifc_idx = fat_cluster_idx / entries_per_cluster;
        const uint32_t ifc_offset = fat_cluster_idx % entries_per_cluster;
        if (ifc_idx >= 32u) return false;

        const uint32_t ifc_cluster = ifc_list[ifc_idx];
        if (ifc_cluster == 0xFFFFFFFFu || ifc_cluster >= clusters_per_card) return false;

        std::vector<uint8_t> buf;
        if (!read_abs_cluster(ifc_cluster, buf)) return false;
        const uint32_t fat_cluster = rd32(buf.data() + static_cast<size_t>(ifc_offset) * 4u);
        if (fat_cluster == 0xFFFFFFFFu || fat_cluster >= clusters_per_card) return false;

        if (!read_abs_cluster(fat_cluster, buf)) return false;
        out_entry = rd32(buf.data() + static_cast<size_t>(fat_offset) * 4u);
        return true;
    }

    bool read_chain_bytes(uint32_t start_rel_cluster, uint32_t byte_len, std::vector<uint8_t>& out) const {
        out.clear();
        if (byte_len == 0) return true;
        out.reserve(byte_len);

        uint32_t cur = start_rel_cluster;
        std::vector<uint8_t> cl_buf;
        uint32_t safety = 0;
        while (out.size() < byte_len && safety < clusters_per_card) {
            ++safety;
            const uint32_t abs_cl = alloc_offset + cur;
            if (!read_abs_cluster(abs_cl, cl_buf)) return false;
            const size_t need = std::min<size_t>(cluster_size, byte_len - out.size());
            out.insert(out.end(), cl_buf.begin(), cl_buf.begin() + static_cast<std::ptrdiff_t>(need));
            if (out.size() >= byte_len) break;

            uint32_t fat = 0;
            if (!read_fat_entry(cur, fat)) return false;
            if ((fat & 0x80000000u) == 0u || fat == 0xFFFFFFFFu) break;
            cur = fat & 0x7FFFFFFFu;
        }
        return out.size() == byte_len;
    }
};

bool is_safe_mc_name(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (unsigned char c : name) {
        if (c < 32 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    return true;
}

std::string read_mc_entry_name(const uint8_t* entry512) {
    char buf[33]{};
    std::memcpy(buf, entry512 + 0x40, 32);
    buf[32] = '\0';
    return std::string(buf);
}

int extract_ps2_mc_dir_recursive(const Ps2McImage& mc,
                                 uint32_t dir_rel_cluster,
                                 uint32_t entry_count,
                                 const fs::path& dst_dir,
                                 int depth) {
    if (depth > 4 || entry_count == 0 || entry_count > 4096) return 0;
    std::vector<uint8_t> dir_bytes;
    if (!mc.read_chain_bytes(dir_rel_cluster, entry_count * 512u, dir_bytes)) {
        return 0;
    }

    int files_written = 0;
    std::error_code ec;
    for (uint32_t i = 0; i < entry_count; ++i) {
        const uint8_t* e = dir_bytes.data() + static_cast<size_t>(i) * 512u;
        const uint16_t mode = Ps2McImage::rd16(e + 0x00);
        if ((mode & 0x8000u) == 0u) continue; // DF_EXISTS
        const uint32_t length = Ps2McImage::rd32(e + 0x04);
        const uint32_t cluster = Ps2McImage::rd32(e + 0x10);
        const std::string name = read_mc_entry_name(e);
        if (!is_safe_mc_name(name)) continue;

        if ((mode & 0x0020u) != 0u) {
            // Subdiretório (ex.: BESLES-53024)
            const fs::path sub = dst_dir / name;
            fs::create_directories(sub, ec);
            files_written += extract_ps2_mc_dir_recursive(mc, cluster, length, sub, depth + 1);
        } else if ((mode & 0x0010u) != 0u) {
            // Arquivo de save
            std::vector<uint8_t> file_data;
            if (!mc.read_chain_bytes(cluster, length, file_data)) continue;
            fs::create_directories(dst_dir, ec);
            std::ofstream out(dst_dir / name, std::ios::binary | std::ios::trunc);
            if (out.is_open()) {
                if (!file_data.empty()) {
                    out.write(reinterpret_cast<const char*>(file_data.data()),
                              static_cast<std::streamsize>(file_data.size()));
                }
                if (out.good()) {
                    ++files_written;
                }
            }
        }
    }
    return files_written;
}

int extract_ps2_mc_image_to_folder(const fs::path& image_path, const fs::path& mc_root, std::string& out_err) {
    Ps2McImage mc;
    if (!mc.load(image_path, out_err)) {
        return -1;
    }

    // Lê a primeira entrada (".") do diretório raiz para obter o número total de entradas da raiz
    std::vector<uint8_t> first_entry;
    if (!mc.read_chain_bytes(mc.rootdir_cluster, 512u, first_entry)) {
        out_err = "Falha ao ler diretorio raiz de " + image_path.filename().string();
        return -1;
    }
    const uint32_t root_count = Ps2McImage::rd32(first_entry.data() + 0x04);
    if (root_count == 0 || root_count > 4096) {
        return 0;
    }

    std::error_code ec;
    fs::create_directories(mc_root, ec);
    return extract_ps2_mc_dir_recursive(mc, mc.rootdir_cluster, root_count, mc_root, 0);
}

bool looks_like_ps2_save_dir(const fs::path& dir) {
    std::error_code ec;
    if (fs::is_regular_file(dir / "icon.sys", ec)) return true;
    const std::string folder_name = dir.filename().string();
    if (!folder_name.empty() && fs::is_regular_file(dir / folder_name, ec)) return true;
    return false;
}

} // namespace

bool browse_backup_folder(std::string& out_folder) {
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
        dialog->SetTitle(L"Select Save Folder");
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
    (void)out_folder;
    return false;
#endif
}

SaveBackupResult perform_save_backup(const std::string& destination_root) {
    SaveBackupResult res{};

    if (destination_root.empty()) {
        res.message = "ERRO: pasta de destino vazia.";
        return res;
    }

    std::error_code ec;
    const fs::path dest_dir = fs::path(destination_root) / make_timestamp_folder_name();
    fs::create_directories(dest_dir, ec);
    if (ec) {
        res.message = "ERRO ao criar pasta de backup: " + ec.message();
        return res;
    }

    auto copy_tree = [&](const fs::path& src_root, const std::string& sub_name) {
        std::error_code lec;
        if (!fs::exists(src_root, lec) || !fs::is_directory(src_root, lec)) {
            return;
        }
        for (const auto& entry : fs::recursive_directory_iterator(src_root, lec)) {
            if (lec) break;
            if (!entry.is_regular_file(lec)) continue;
            const fs::path rel = fs::relative(entry.path(), src_root, lec);
            if (lec) continue;
            const fs::path dst = dest_dir / sub_name / rel;
            fs::create_directories(dst.parent_path(), lec);
            if (fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing, lec)) {
                ++res.files_copied;
            }
        }
    };

    const fs::path active_mc = resolve_active_mc_root();
    copy_tree(active_mc, "mc0");
    copy_tree(fs::path("savestates"), "savestates");

    res.destination_path = dest_dir.string();
    if (res.files_copied == 0) {
        res.success = true;
        res.message = "Pasta criada (" + res.destination_path + "), mas nenhum arquivo de save foi encontrado em " + active_mc.string() + ".";
    } else {
        res.success = true;
        res.message = "Backup concluido! " + std::to_string(res.files_copied) +
                      " arquivo(s) copiado(s) para: " + res.destination_path;
    }
    return res;
}

bool browse_import_save_file(std::string& out_file) {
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
            dialog->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
        }
        const COMDLG_FILTERSPEC filters[] = {
            {L"PS2 / PCSX2 Saves (*.ps2;*.mcd;*.mcr;*.abstate)", L"*.ps2;*.mcd;*.mcr;*.abstate"},
            {L"PCSX2 Memory Card (*.ps2;*.mcd;*.mcr)", L"*.ps2;*.mcd;*.mcr"},
            {L"All Files (*.*)", L"*.*"}
        };
        dialog->SetFileTypes(3, filters);
        dialog->SetTitle(L"Import Save or PCSX2 Memory Card");
        if (SUCCEEDED(dialog->Show(nullptr))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
                PWSTR path_w = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path_w)) && path_w != nullptr) {
                    const int len = WideCharToMultiByte(CP_UTF8, 0, path_w, -1, nullptr, 0, nullptr, nullptr);
                    if (len > 1) {
                        std::string utf8(static_cast<size_t>(len - 1), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, path_w, -1, utf8.data(), len, nullptr, nullptr);
                        out_file = std::move(utf8);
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
    (void)out_file;
    return false;
#endif
}

SaveBackupResult import_save_file(const std::string& source_file) {
    SaveBackupResult res{};
    std::error_code ec;

    const fs::path src(source_file);
    if (!fs::exists(src, ec) || !fs::is_regular_file(src, ec)) {
        res.message = "ERRO: arquivo nao encontrado: " + source_file;
        return res;
    }

    const std::string ext = to_lower_str(src.extension().string());
    const fs::path mc_root = resolve_active_mc_root();

    if (is_ps2_mc_image_ext(src)) {
        std::string err;
        const int extracted = extract_ps2_mc_image_to_folder(src, mc_root, err);
        if (extracted < 0) {
            res.message = "ERRO ao extrair Memory Card: " + err;
            return res;
        }
        if (extracted == 0) {
            res.message = "Nenhum save encontrado dentro de " + src.filename().string() + ".";
            return res;
        }
        res.success = true;
        res.files_copied = extracted;
        res.destination_path = mc_root.string();
        res.message = "Memory Card importado! " + std::to_string(extracted) +
                      " arquivo(s) extraido(s) para " + mc_root.string() + ".";
        return res;
    }

    if (ext == ".abstate") {
        const fs::path dst = fs::path("savestates") / src.filename();
        fs::create_directories(dst.parent_path(), ec);
        if (!fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec)) {
            res.message = "ERRO ao importar Save State: " + ec.message();
            return res;
        }
        res.success = true;
        res.files_copied = 1;
        res.destination_path = dst.string();
        res.message = "Save State importado para " + dst.string();
        return res;
    }

    const fs::path dst = mc_root / src.filename();
    fs::create_directories(dst.parent_path(), ec);
    if (!fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec)) {
        res.message = "ERRO ao importar arquivo de save: " + ec.message();
        return res;
    }
    res.success = true;
    res.files_copied = 1;
    res.destination_path = dst.string();
    res.message = "Arquivo importado para " + dst.string();
    return res;
}

SaveBackupResult import_save_folder(const std::string& source_folder) {
    SaveBackupResult res{};
    std::error_code ec;

    const fs::path src(source_folder);
    if (!fs::exists(src, ec) || !fs::is_directory(src, ec)) {
        res.message = "ERRO: pasta invalida: " + source_folder;
        return res;
    }

    const fs::path mc_root = resolve_active_mc_root();
    fs::create_directories(mc_root, ec);

    // 1. Verifica se há imagens Memory Card do PCSX2 (.ps2 / .mcd / .mcr) na pasta selecionada
    std::vector<fs::path> mc_images;
    for (const auto& entry : fs::directory_iterator(src, ec)) {
        if (ec) break;
        if (entry.is_regular_file(ec) && is_ps2_mc_image_ext(entry.path())) {
            mc_images.push_back(entry.path());
        }
    }

    if (!mc_images.empty()) {
        int total_extracted = 0;
        int cards_ok = 0;
        std::string last_err;
        for (const fs::path& img : mc_images) {
            std::string err;
            const int n = extract_ps2_mc_image_to_folder(img, mc_root, err);
            if (n >= 0) {
                ++cards_ok;
                total_extracted += n;
            } else {
                last_err = err;
            }
        }
        res.destination_path = mc_root.string();
        res.files_copied = total_extracted;
        if (total_extracted > 0) {
            res.success = true;
            res.message = std::to_string(cards_ok) + " Memory Card(s) importado(s)! " +
                          std::to_string(total_extracted) + " arquivo(s) extraido(s) para " + mc_root.string() + ".";
        } else if (!last_err.empty()) {
            res.message = "ERRO ao ler Memory Card(s): " + last_err;
        } else {
            res.message = "Os arquivos .ps2 encontrados estavam vazios (nenhum save dentro).";
        }
        return res;
    }

    // 2. Se a pasta selecionada já é um diretório de save (ex.: BESLES-53024 com icon.sys),
    //    copia para <mc_root>/<BESLES-53024>/; caso contrário, copia o conteúdo direto para <mc_root>/
    //    para suportar seleção de uma pasta-mãe (ex.: mc0/ contendo BESLES-53024/).
    const fs::path dst_root = looks_like_ps2_save_dir(src) ? (mc_root / src.filename()) : mc_root;
    fs::create_directories(dst_root, ec);
    for (const auto& entry : fs::recursive_directory_iterator(src, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        if (is_ps2_mc_image_ext(entry.path())) {
            std::string err;
            const int n = extract_ps2_mc_image_to_folder(entry.path(), mc_root, err);
            if (n > 0) res.files_copied += n;
            continue;
        }
        const fs::path rel = fs::relative(entry.path(), src, ec);
        if (ec) continue;
        const fs::path dst = dst_root / rel;
        fs::create_directories(dst.parent_path(), ec);
        if (fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing, ec)) {
            ++res.files_copied;
        }
    }

    res.success = res.files_copied > 0;
    res.destination_path = dst_root.string();
    res.message = res.success
        ? ("Pasta importada! " + std::to_string(res.files_copied) + " arquivo(s) copiado(s) para " + dst_root.string())
        : "Nenhum arquivo de save encontrado na pasta selecionada.";
    return res;
}

} // namespace ab_runtime
