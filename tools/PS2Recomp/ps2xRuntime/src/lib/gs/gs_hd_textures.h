#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincodec.h>
#endif

#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include "xxhash.h"

namespace gs_hd_tex {

inline std::atomic<bool> g_hdEnabled{false};
inline std::atomic<uint64_t> g_hdTexGen{0ull};
inline std::atomic<uint64_t> g_hdReadyVersion{0ull};

struct HdImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint32_t> rgba;
};

struct PairKey {
    uint64_t texHash = 0;
    uint64_t clutHash = 0;
    bool operator==(const PairKey& o) const noexcept {
        return texHash == o.texHash && clutHash == o.clutHash;
    }
};

struct PairKeyHash {
    size_t operator()(const PairKey& k) const noexcept {
        uint64_t h = k.texHash ^ (k.clutHash * 0x9E3779B97F4A7C15ull);
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 27;
        return static_cast<size_t>(h);
    }
};

struct DecodeJob {
    PairKey key{};
    std::filesystem::path path;
    uint64_t gen = 0;
    uint32_t origW = 0;
    uint32_t origH = 0;
};

inline bool decodeImageToRgbaWithFactory(
#if defined(_WIN32)
    IWICImagingFactory* factory,
#else
    void* factory,
#endif
    const std::filesystem::path& filePath, HdImage& out) {
#if defined(_WIN32)
    if (!factory) return false;
    bool ok = false;
    IWICBitmapDecoder* decoder = nullptr;
    HRESULT hr = factory->CreateDecoderFromFilename(filePath.wstring().c_str(), nullptr,
                                                    GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
    if (SUCCEEDED(hr) && decoder) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                if (SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                               WICBitmapDitherTypeNone, nullptr, 0.0,
                                               WICBitmapPaletteTypeCustom))) {
                    UINT w = 0, h = 0;
                    if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
                        out.width = w;
                        out.height = h;
                        out.rgba.resize(static_cast<size_t>(w) * h);
                        const UINT stride = w * 4u;
                        const UINT bufSize = stride * h;
                        if (SUCCEEDED(conv->CopyPixels(nullptr, stride, bufSize,
                                                       reinterpret_cast<BYTE*>(out.rgba.data())))) {
                            // Packs do PCSX2 armazenam o alpha nativo do GS PS2 (0..128) diretamente no PNG.
                            ok = true;
                        }
                    }
                }
                conv->Release();
            }
            frame->Release();
        }
        decoder->Release();
    }
    return ok;
#else
    (void)factory;
    (void)filePath;
    (void)out;
    return false;
#endif
}

struct HdTexRegistry {
    std::mutex mtx;
    std::condition_variable cv;
    uint64_t indexedGen = 0ull;
    // Mapeamento exato PCSX2: (TEX0Hash, CLUTHash) -> arquivo PNG
    std::unordered_map<PairKey, std::filesystem::path, PairKeyHash> pairToPath;
    // Mapeamento sem CLUT (texturas diretas CT32/CT24/CT16)
    std::unordered_map<uint64_t, std::filesystem::path> texOnlyToPath;
    // Fallback seguro: TEX0Hash que possui EXATAMENTE 1 arquivo PNG no pack inteiro
    // (cobre diferenças sutis de CLUT 16-bit / alpha dinâmico sem afetar texturas multi-CLUT)
    std::unordered_map<uint64_t, std::filesystem::path> uniqueTexToPath;
    // Cache em RAM das texturas HD já decodificadas
    std::unordered_map<PairKey, HdImage, PairKeyHash> decodedCache;
    // Conjunto de chaves que falharam ou já estão na fila assíncrona
    std::unordered_set<PairKey, PairKeyHash> inFlightOrFailed;
    std::deque<DecodeJob> queue;
    bool workersStarted = false;
    bool stopWorkers = false;
    std::vector<std::thread> workers;
    uint32_t logHits = 0;

    ~HdTexRegistry() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stopWorkers = true;
        }
        cv.notify_all();
        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }
    }

    void workerLoop() {
#if defined(_WIN32)
        // Mantém workers em prioridade abaixo do normal para nunca roubar CPU do combate / thread GS
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool needUninit = SUCCEEDED(hrInit);
        IWICImagingFactory* factory = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
#else
        void* factory = nullptr;
#endif
        while (true) {
            DecodeJob job{};
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv.wait(lk, [&]() { return stopWorkers || !queue.empty(); });
                if (stopWorkers) break;
                job = std::move(queue.front());
                queue.pop_front();
            }

            HdImage img{};
            const bool ok = decodeImageToRgbaWithFactory(factory, job.path, img);

            {
                std::lock_guard<std::mutex> lk(mtx);
                if (job.gen != indexedGen) continue;
                if (ok) {
                    if (logHits < 12u) {
                        std::cout << "[HD-TEX] Substituida: " << job.path.filename().string()
                                  << " (" << job.origW << "x" << job.origH
                                  << " -> " << img.width << "x" << img.height << ")\n";
                        ++logHits;
                    }
                    decodedCache.emplace(job.key, std::move(img));
                    inFlightOrFailed.erase(job.key);
                    g_hdReadyVersion.fetch_add(1ull, std::memory_order_release);
                }
                // Se falhou, mantém em inFlightOrFailed para não tentar decodificar novamente.
            }
        }
#if defined(_WIN32)
        if (factory) factory->Release();
        if (needUninit) CoUninitialize();
#endif
    }

    void ensureWorkersLocked() {
        if (workersStarted) return;
        workersStarted = true;
        constexpr int kNumWorkers = 3;
        workers.reserve(kNumWorkers);
        for (int i = 0; i < kNumWorkers; ++i) {
            workers.emplace_back([this]() { workerLoop(); });
        }
    }
};

inline HdTexRegistry& registry() {
    static HdTexRegistry r;
    return r;
}

inline std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline bool isSupportedImageExt(const std::filesystem::path& p) {
    const std::string ext = toLowerAscii(p.extension().string());
    return ext == ".png" || ext == ".bmp" || ext == ".jpg" || ext == ".jpeg" || ext == ".tif" || ext == ".tiff";
}

inline bool parseHexToken(const std::string& tok, uint64_t& out) {
    if (tok.empty() || tok.size() > 16u) return false;
    for (char c : tok) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    try {
        out = std::stoull(tok, nullptr, 16);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool parsePcsx2Filename(const std::string& stem, uint64_t& outTexHash, uint64_t& outClutHash, bool& outHasClut) {
    outTexHash = 0;
    outClutHash = 0;
    outHasClut = false;

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= stem.size()) {
        size_t dash = stem.find('-', start);
        if (dash == std::string::npos) {
            parts.push_back(stem.substr(start));
            break;
        }
        parts.push_back(stem.substr(start, dash - start));
        start = dash + 1;
    }
    if (parts.empty()) return false;

    for (const auto& p : parts) {
        const std::string lp = toLowerAscii(p);
        if (lp.size() >= 4u && lp.substr(0, 3) == "mip" && lp != "mip0") {
            return false;
        }
    }

    size_t idx0 = 0;
    // Suporta prefixo opcional de escala como "4.0x-<texHash>-<clutHash>-<flags>"
    if (parts.size() >= 3u && !parts[0].empty() && (parts[0].back() == 'x' || parts[0].back() == 'X')) {
        bool looksScale = parts[0].size() >= 2u;
        for (size_t i = 0; i + 1 < parts[0].size(); ++i) {
            char c = parts[0][i];
            if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') {
                looksScale = false;
                break;
            }
        }
        if (looksScale) idx0 = 1u;
    }

    if (idx0 >= parts.size() || !parseHexToken(parts[idx0], outTexHash)) return false;

    if (parts.size() >= idx0 + 3u) {
        uint64_t second = 0;
        if (parseHexToken(parts[idx0 + 1u], second)) {
            uint64_t third = 0;
            const std::string& p2 = parts[idx0 + 2u];
            if (parseHexToken(p2, third) || (!p2.empty() && (p2[0] == 'R' || p2[0] == 'r'))) {
                outClutHash = second;
                outHasClut = true;
                return true;
            }
        }
    }
    return true;
}

inline void ensureIndexedLocked(HdTexRegistry& reg, uint64_t curGen) {
    if (reg.indexedGen == curGen) return;
    reg.indexedGen = curGen;
    reg.pairToPath.clear();
    reg.texOnlyToPath.clear();
    reg.uniqueTexToPath.clear();
    reg.decodedCache.clear();
    reg.inFlightOrFailed.clear();
    reg.queue.clear();
    reg.logHits = 0;
    reg.ensureWorkersLocked();

    namespace fs = std::filesystem;
    const fs::path dirs[2] = { fs::path("mods") / "replacements", fs::path("textures") / "replacements" };
    size_t indexedFiles = 0;
    std::unordered_map<uint64_t, uint32_t> texHashCounts;
    for (const fs::path& root : dirs) {
        std::error_code ec;
        if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) continue;
        for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) { ec.clear(); continue; }
            std::error_code fec;
            if (!entry.is_regular_file(fec) || !isSupportedImageExt(entry.path())) continue;
            uint64_t texH = 0, clutH = 0;
            bool hasClut = false;
            if (parsePcsx2Filename(entry.path().stem().string(), texH, clutH, hasClut)) {
                if (hasClut) {
                    reg.pairToPath.try_emplace(PairKey{texH, clutH}, entry.path());
                    uint32_t& cnt = texHashCounts[texH];
                    ++cnt;
                    if (cnt == 1u) {
                        reg.uniqueTexToPath.emplace(texH, entry.path());
                    } else if (cnt == 2u) {
                        reg.uniqueTexToPath.erase(texH);
                    }
                } else {
                    reg.texOnlyToPath.try_emplace(texH, entry.path());
                }
                ++indexedFiles;
            }
        }
    }
    if (indexedFiles > 0) {
        std::cout << "[HD-TEX] Indexadas " << indexedFiles << " texturas HD ("
                  << reg.pairToPath.size() << " com CLUT, " << reg.texOnlyToPath.size()
                  << " diretas, " << reg.uniqueTexToPath.size() << " fallback unico)\n";
    }
}

inline void setEnabled(bool enabled) {
    const bool prev = g_hdEnabled.exchange(enabled, std::memory_order_acq_rel);
    if (prev != enabled) {
        g_hdTexGen.fetch_add(1ull, std::memory_order_acq_rel);
    } else if (enabled && g_hdTexGen.load(std::memory_order_acquire) == 0ull) {
        g_hdTexGen.fetch_add(1ull, std::memory_order_acq_rel);
    }
}

inline void forceReload() {
    g_hdTexGen.fetch_add(1ull, std::memory_order_acq_rel);
}

inline uint64_t currentGen() {
    return g_hdEnabled.load(std::memory_order_acquire) ? g_hdTexGen.load(std::memory_order_acquire) : 0ull;
}

inline uint64_t readyVersion() {
    return g_hdReadyVersion.load(std::memory_order_acquire);
}

inline bool supportsDirectBlockHash(uint32_t tpsm, uint32_t w, uint32_t h) noexcept {
    switch (tpsm) {
        case 0x00u: return w >= 8u && h >= 8u;
        case 0x02u:
        case 0x0Au: return w >= 16u && h >= 8u;
        case 0x13u: return w >= 16u && h >= 16u;
        case 0x14u: return w >= 32u && h >= 16u;
        default: return false;
    }
}

// Calcula o hash XXH3_64bits de textura + CLUT exatamente como o PCSX2
inline void computePcsx2Hashes(const uint8_t* vram, size_t vramSize, const uint8_t* clut,
                               uint32_t tbp0, uint32_t tbw, uint32_t tpsm, uint32_t csa,
                               uint32_t w, uint32_t h, const uint32_t* ps2Rgba,
                               const uint8_t* expandedIdx,
                               uint64_t& outTexHash, uint64_t& outClutHash,
                               uint64_t& outClutHash16) {
    outTexHash = 0;
    outClutHash = 0;
    outClutHash16 = 0;
    if (!vram || vramSize < 256u || w == 0u || h == 0u) return;

    const bool is4Bit = (tpsm == 0x14u || tpsm == 0x24u || tpsm == 0x2Cu);
    const bool is8Bit = (tpsm == 0x13u || tpsm == 0x1Bu);
    if ((is4Bit || is8Bit) && clut) {
        uint32_t pal[256];
        uint32_t pal16[256];
        const uint32_t count = is4Bit ? 16u : 256u;
        const uint32_t base = (csa * 16u) & 0xFFu;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t px = 0u;
            std::memcpy(&px, clut + ((base + i) & 0xFFu) * 4u, 4u);
            pal[i] = px;
            // PCSX2 expande CLUT 16-bit com (c << 3) sem replicar os 3 bits baixos
            pal16[i] = px & 0xFFF8F8F8u;
        }
        outClutHash = XXH3_64bits(pal, static_cast<size_t>(count) * 4u);
        outClutHash16 = XXH3_64bits(pal16, static_cast<size_t>(count) * 4u);
    }

    static constexpr uint8_t kBlockC32[4][8] = {
        { 0,  1,  4,  5, 16, 17, 20, 21},
        { 2,  3,  6,  7, 18, 19, 22, 23},
        { 8,  9, 12, 13, 24, 25, 28, 29},
        {10, 11, 14, 15, 26, 27, 30, 31},
    };
    static constexpr uint8_t kBlockC16[8][4] = {
        { 0,  2,  8, 10},
        { 1,  3,  9, 11},
        { 4,  6, 12, 14},
        { 5,  7, 13, 15},
        {16, 18, 24, 26},
        {17, 19, 25, 27},
        {20, 22, 28, 30},
        {21, 23, 29, 31},
    };
    static constexpr uint8_t kBlockC16S[8][4] = {
        { 0,  2, 16, 18},
        { 1,  3, 17, 19},
        { 8, 10, 24, 26},
        { 9, 11, 25, 27},
        { 4,  6, 20, 22},
        { 5,  7, 21, 23},
        {12, 14, 28, 30},
        {13, 15, 29, 31},
    };

    uint32_t bsX = 0, bsY = 0, pageW = 0, pageH = 0;
    bool fullMask = false;
    int tableKind = 0;
    switch (tpsm) {
        case 0x00u: bsX = 8; bsY = 8; pageW = 64; pageH = 32; fullMask = true; tableKind = 0; break;
        case 0x02u: bsX = 16; bsY = 8; pageW = 64; pageH = 64; fullMask = true; tableKind = 1; break;
        case 0x0Au: bsX = 16; bsY = 8; pageW = 64; pageH = 64; fullMask = true; tableKind = 2; break;
        case 0x13u: bsX = 16; bsY = 16; pageW = 128; pageH = 64; fullMask = true; tableKind = 0; break;
        case 0x14u: bsX = 32; bsY = 16; pageW = 128; pageH = 128; fullMask = true; tableKind = 1; break;
        default: fullMask = false; break;
    }

    if (fullMask && w >= bsX && h >= bsY) {
        const uint32_t effTbw = std::max<uint32_t>(tbw, 1u);
        const uint32_t pagesPerRow = (pageW == 128u) ? std::max<uint32_t>(1u, (effTbw + 1u) >> 1u) : effTbw;
        const uint32_t blockMask = static_cast<uint32_t>((vramSize / 256u) - 1u);

        XXH3_state_t st;
        XXH3_64bits_reset(&st);
        for (uint32_t y = 0; y < h; y += bsY) {
            const uint32_t pageY = y / pageH;
            const uint32_t blkYInPage = (y % pageH) / bsY;
            for (uint32_t x = 0; x < w; x += bsX) {
                const uint32_t pageX = x / pageW;
                const uint32_t blkXInPage = (x % pageW) / bsX;
                uint32_t blkInPage = 0;
                if (tableKind == 0) blkInPage = kBlockC32[blkYInPage][blkXInPage];
                else if (tableKind == 1) blkInPage = kBlockC16[blkYInPage][blkXInPage];
                else blkInPage = kBlockC16S[blkYInPage][blkXInPage];

                const uint32_t blkIdx = (tbp0 + (pageY * pagesPerRow + pageX) * 32u + blkInPage) & blockMask;
                XXH3_64bits_update(&st, vram + static_cast<size_t>(blkIdx) * 256u, 256u);
            }
        }
        outTexHash = XXH3_64bits_digest(&st);
    } else if ((is4Bit || is8Bit) && expandedIdx) {
        outTexHash = XXH3_64bits(expandedIdx, static_cast<size_t>(w) * h);
    } else if (ps2Rgba) {
        outTexHash = XXH3_64bits(ps2Rgba, static_cast<size_t>(w) * h * 4u);
    }
}

/// Consulta O(1) para promover uma textura já marcada como pendingHd sem recalcular hash nem ler VRAM!
inline bool tryConsumeReadyByKey(const PairKey& key,
                                 const uint32_t*& outRgba, uint32_t& outW, uint32_t& outH) {
    const uint64_t gen = currentGen();
    if (gen == 0ull || key.texHash == 0ull) return false;

    HdTexRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mtx);
    if (reg.indexedGen != gen) return false;
    auto cit = reg.decodedCache.find(key);
    if (cit == reg.decodedCache.end()) return false;
    outRgba = cit->second.rgba.data();
    outW = cit->second.width;
    outH = cit->second.height;
    return true;
}

/// 100% NÃO-BLOQUEANTE na thread GS D3D11!
/// - Se a textura HD já estiver decodificada em RAM, retorna true e preenche outRgba/outW/outH.
/// - Se existir no disco mas ainda não foi decodificada, enfileira no worker em background,
///   define outPending=true, outResolvedKey=cacheKey e retorna false imediatamente (zero queda de FPS!).
inline bool tryGetReplacementPcsx2Async(uint64_t pcsx2TexHash, uint64_t pcsx2ClutHash,
                                        uint64_t pcsx2ClutHash16, bool isIndexed,
                                        uint32_t origW, uint32_t origH,
                                        const uint32_t*& outRgba, uint32_t& outW, uint32_t& outH,
                                        bool& outPending, PairKey& outResolvedKey) {
    outPending = false;
    outResolvedKey = PairKey{0ull, 0ull};
    const uint64_t gen = currentGen();
    if (gen == 0ull || pcsx2TexHash == 0ull) return false;

    HdTexRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mtx);
    ensureIndexedLocked(reg, gen);
    if (reg.pairToPath.empty() && reg.texOnlyToPath.empty()) return false;

    PairKey cacheKey{pcsx2TexHash, isIndexed ? pcsx2ClutHash : 0ull};
    const std::filesystem::path* foundPath = nullptr;

    if (isIndexed) {
        auto it = reg.pairToPath.find(cacheKey);
        if (it != reg.pairToPath.end()) {
            foundPath = &it->second;
        } else if (pcsx2ClutHash16 != pcsx2ClutHash) {
            PairKey k16{pcsx2TexHash, pcsx2ClutHash16};
            auto it16 = reg.pairToPath.find(k16);
            if (it16 != reg.pairToPath.end()) {
                foundPath = &it16->second;
                cacheKey = k16;
            }
        }
    }
    if (!foundPath) {
        auto it2 = reg.texOnlyToPath.find(pcsx2TexHash);
        if (it2 != reg.texOnlyToPath.end()) {
            foundPath = &it2->second;
            cacheKey.clutHash = 0ull;
        }
    }
    if (!foundPath && isIndexed) {
        auto itU = reg.uniqueTexToPath.find(pcsx2TexHash);
        if (itU != reg.uniqueTexToPath.end()) {
            foundPath = &itU->second;
            cacheKey.clutHash = 0ull;
        }
    }
    if (!foundPath) return false;

    auto cit = reg.decodedCache.find(cacheKey);
    if (cit != reg.decodedCache.end()) {
        outRgba = cit->second.rgba.data();
        outW = cit->second.width;
        outH = cit->second.height;
        outResolvedKey = cacheKey;
        return true;
    }

    // Não decodificada ainda: enfileira em background e retorna sem travar o GS!
    if (reg.inFlightOrFailed.insert(cacheKey).second) {
        reg.queue.push_back(DecodeJob{cacheKey, *foundPath, gen, origW, origH});
        reg.cv.notify_one();
    }
    outPending = true;
    outResolvedKey = cacheKey;
    return false;
}

} // namespace gs_hd_tex
