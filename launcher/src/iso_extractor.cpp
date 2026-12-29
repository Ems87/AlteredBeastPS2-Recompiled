#include "iso_extractor.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <vector>

namespace ab_launcher {

namespace {

constexpr uint64_t kSectorSize = 2048ull;

struct IsoEntry {
    std::string rel_path;
    uint32_t lba = 0;
    uint32_t size = 0;
};

inline uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

std::string to_upper_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

std::string strip_iso_version(std::string name) {
    const size_t semi = name.rfind(';');
    if (semi != std::string::npos) {
        name.erase(semi);
    }
    while (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    return name;
}

bool read_directory_recursive(std::ifstream& iso,
                              uint32_t dir_lba,
                              uint32_t dir_size,
                              const std::string& prefix,
                              std::vector<IsoEntry>& out_files,
                              int depth) {
    if (depth > 16 || dir_size == 0 || dir_size > 32u * 1024u * 1024u) {
        return false;
    }

    std::vector<uint8_t> buf(dir_size);
    iso.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(dir_lba) * kSectorSize), std::ios::beg);
    iso.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(dir_size));
    if (!iso.good()) {
        return false;
    }

    size_t pos = 0;
    while (pos < buf.size()) {
        const uint8_t rec_len = buf[pos];
        if (rec_len == 0) {
            // Avança para o próximo setor de 2048 bytes
            const size_t next_sector = ((pos / kSectorSize) + 1u) * kSectorSize;
            if (next_sector <= pos || next_sector >= buf.size()) break;
            pos = next_sector;
            continue;
        }
        if (rec_len < 34 || pos + rec_len > buf.size()) {
            break;
        }

        const uint32_t extent_lba = read_u32_le(&buf[pos + 2]);
        const uint32_t data_len = read_u32_le(&buf[pos + 10]);
        const uint8_t flags = buf[pos + 25];
        const uint8_t name_len = buf[pos + 32];

        if (name_len > 0 && pos + 33u + name_len <= pos + rec_len) {
            const uint8_t first = buf[pos + 33];
            // Ignora '.' (0x00) e '..' (0x01)
            if (!(name_len == 1 && (first == 0x00 || first == 0x01))) {
                std::string name(reinterpret_cast<const char*>(&buf[pos + 33]), name_len);
                name = strip_iso_version(std::move(name));
                if (!name.empty()) {
                    const std::string full_rel = prefix.empty() ? name : (prefix + "/" + name);
                    const bool is_dir = (flags & 0x02u) != 0u;
                    if (is_dir) {
                        if (!read_directory_recursive(iso, extent_lba, data_len, full_rel, out_files, depth + 1)) {
                            return false;
                        }
                    } else {
                        out_files.push_back(IsoEntry{full_rel, extent_lba, data_len});
                    }
                }
            }
        }
        pos += rec_len;
    }
    return true;
}

bool parse_iso_entries(const std::filesystem::path& iso_path,
                       std::vector<IsoEntry>& out_files,
                       std::string& out_error) {
    out_files.clear();
    std::ifstream iso(iso_path, std::ios::binary);
    if (!iso.is_open()) {
        out_error = "Could not open the selected .iso file.";
        return false;
    }

    uint8_t pvd[kSectorSize]{};
    iso.seekg(static_cast<std::streamoff>(16ull * kSectorSize), std::ios::beg);
    iso.read(reinterpret_cast<char*>(pvd), static_cast<std::streamsize>(kSectorSize));
    if (!iso.good() || pvd[0] != 0x01 || std::memcmp(pvd + 1, "CD001", 5) != 0) {
        out_error = "Invalid ISO9660 disc image (CD001 header not found).";
        return false;
    }

    const uint8_t* root_rec = pvd + 156;
    const uint32_t root_lba = read_u32_le(root_rec + 2);
    const uint32_t root_size = read_u32_le(root_rec + 10);

    if (!read_directory_recursive(iso, root_lba, root_size, "", out_files, 0)) {
        out_error = "Failed to read ISO9660 directory table.";
        return false;
    }
    return true;
}

} // namespace

IsoValidationResult validate_altered_beast_iso(const std::filesystem::path& iso_path) {
    IsoValidationResult res{};
    std::vector<IsoEntry> files;
    if (!parse_iso_entries(iso_path, files, res.error)) {
        return res;
    }

    bool found_elf = false;
    bool found_syscnf = false;
    for (const auto& e : files) {
        res.total_bytes += e.size;
        const std::string up = to_upper_ascii(e.rel_path);
        if (up == "SLES_530.24") {
            found_elf = true;
            res.serial = "SLES-53024";
        } else if (up == "SYSTEM.CNF") {
            found_syscnf = true;
        }
    }

    res.file_count = files.size();
    if (!found_elf) {
        res.error = "This disc image is not Altered Beast Europe (SLES_530.24 not found).";
        return res;
    }
    if (!found_syscnf) {
        res.error = "SYSTEM.CNF missing from disc image.";
        return res;
    }

    res.valid = true;
    return res;
}

bool extract_altered_beast_iso(const std::filesystem::path& iso_path,
                               const std::filesystem::path& dest_game_dir,
                               const std::filesystem::path& dest_elf_dir,
                               const IsoProgressCallback& on_progress,
                               const std::atomic<bool>& cancel_flag,
                               std::string& out_error) {
    namespace fs = std::filesystem;
    std::vector<IsoEntry> files;
    if (!parse_iso_entries(iso_path, files, out_error)) {
        return false;
    }

    uint64_t total_bytes = 0;
    for (const auto& e : files) {
        total_bytes += e.size;
    }

    std::ifstream iso(iso_path, std::ios::binary);
    if (!iso.is_open()) {
        out_error = "Failed to open ISO for extraction.";
        return false;
    }

    std::error_code ec;
    fs::create_directories(dest_game_dir, ec);
    fs::create_directories(dest_elf_dir, ec);

    std::vector<char> chunk(1024u * 1024u);
    uint64_t done_bytes = 0;

    for (const auto& e : files) {
        if (cancel_flag.load(std::memory_order_acquire)) {
            out_error = "Installation cancelled by user.";
            return false;
        }

        const fs::path dst_file = dest_game_dir / fs::path(e.rel_path);
        fs::create_directories(dst_file.parent_path(), ec);

        std::ofstream out(dst_file, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            out_error = "Failed to create output file: " + dst_file.string();
            return false;
        }

        iso.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(e.lba) * kSectorSize), std::ios::beg);
        uint32_t remaining = e.size;
        while (remaining > 0) {
            if (cancel_flag.load(std::memory_order_acquire)) {
                out_error = "Installation cancelled by user.";
                return false;
            }
            const uint32_t to_read = (remaining < chunk.size()) ? remaining : static_cast<uint32_t>(chunk.size());
            iso.read(chunk.data(), static_cast<std::streamsize>(to_read));
            if (!iso.good()) {
                out_error = "Read error while extracting " + e.rel_path;
                return false;
            }
            out.write(chunk.data(), static_cast<std::streamsize>(to_read));
            if (!out.good()) {
                out_error = "Write error while extracting " + e.rel_path;
                return false;
            }
            remaining -= to_read;
            done_bytes += to_read;
            if (on_progress) {
                on_progress(done_bytes, total_bytes, e.rel_path);
            }
        }
        out.close();

        if (to_upper_ascii(e.rel_path) == "SLES_530.24") {
            fs::copy_file(dst_file, dest_elf_dir / "SLES_530.24", fs::copy_options::overwrite_existing, ec);
        }
    }

    return true;
}

} // namespace ab_launcher
