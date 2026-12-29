#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if !defined(PS2X_HAS_FFMPEG)
#define PS2X_HAS_FFMPEG 1
#endif

#if PS2X_HAS_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#endif

namespace ps2x_hd_video {

struct AfsSfdEntry {
    uint64_t startOff = 0;
    uint64_t endOff = 0;
    std::string stem;
};

struct PlayerState {
    std::mutex mtx;
    std::atomic<bool> enabled{false};
    std::atomic<bool> activeAnyVideo{false};
    std::atomic<bool> activeTitleLoop{false};
    std::atomic<uint64_t> lastSfdSeq{0};
    std::atomic<uint64_t> firstDecodeForSeq{0};
    std::atomic<int64_t> firstDecodeTimeNs{0};
    std::atomic<int64_t> lastDecodeTimeNs{0};

    std::string lastSfdStem;
    uint64_t startedSfdSeq = 0;
    std::chrono::steady_clock::time_point lastSfdTime{};
    std::unordered_map<std::string, std::vector<AfsSfdEntry>> afsCache;

    bool active = false;
    bool isTitleLoop = false;
    bool paused = false;
    std::chrono::steady_clock::time_point startTime{};
    std::chrono::steady_clock::time_point pauseStart{};
    double pausedAccumSec = 0.0;

    int width = 0;
    int height = 0;
    double timeBase = 1.0 / 30.0;
    double frameDurSec = 1.0 / 25.0;
    double durationSec = 0.0;
    double curPtsSec = -1.0;
    bool eof = false;
    std::vector<uint8_t> rgbaFrame;
    uint64_t frameSerial = 0;

#if PS2X_HAS_FFMPEG
    AVFormatContext* fmtCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    SwsContext* swsCtx = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* rgbaAvFrame = nullptr;
    AVPacket* pkt = nullptr;
    int videoStreamIdx = -1;
#endif
};

inline int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline PlayerState& state() {
    static PlayerState s;
    return s;
}

inline std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline void closeDecoderLocked(PlayerState& s) {
    s.active = false;
    s.isTitleLoop = false;
    s.activeAnyVideo.store(false, std::memory_order_release);
    s.activeTitleLoop.store(false, std::memory_order_release);
    s.paused = false;
    s.pausedAccumSec = 0.0;
    s.curPtsSec = -1.0;
    s.durationSec = 0.0;
    s.eof = false;
#if PS2X_HAS_FFMPEG
    if (s.swsCtx) { sws_freeContext(s.swsCtx); s.swsCtx = nullptr; }
    if (s.pkt) { av_packet_free(&s.pkt); s.pkt = nullptr; }
    if (s.rgbaAvFrame) { av_frame_free(&s.rgbaAvFrame); s.rgbaAvFrame = nullptr; }
    if (s.frame) { av_frame_free(&s.frame); s.frame = nullptr; }
    if (s.codecCtx) { avcodec_free_context(&s.codecCtx); s.codecCtx = nullptr; }
    if (s.fmtCtx) { avformat_close_input(&s.fmtCtx); s.fmtCtx = nullptr; }
    s.videoStreamIdx = -1;
#endif
}

inline std::filesystem::path findMatchingMp4(const std::string& stem) {
    namespace fs = std::filesystem;
    if (stem.empty()) return {};
    const std::string lowerStem = toLowerAscii(stem);

    const fs::path root = fs::path("mods") / "videos";
    std::error_code ec;
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) return {};

    std::string altStem1 = lowerStem + "_pal";
    std::string altStem2 = lowerStem;
    if (altStem2.size() > 4u && altStem2.substr(altStem2.size() - 4u) == "_pal") {
        altStem2.resize(altStem2.size() - 4u);
    }

    fs::path fallbackMatch;
    for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) { ec.clear(); continue; }
        std::error_code fec;
        if (!entry.is_regular_file(fec)) continue;
        const std::string ext = toLowerAscii(entry.path().extension().string());
        if (ext != ".mp4" && ext != ".mkv" && ext != ".webm" && ext != ".avi") continue;

        const std::string fstem = toLowerAscii(entry.path().stem().string());
        if (fstem == lowerStem) {
            return entry.path();
        }
        if (fallbackMatch.empty() && (fstem == altStem1 || fstem == altStem2)) {
            fallbackMatch = entry.path();
        }
    }
    return fallbackMatch;
}

inline bool decodeNextFrameLocked(PlayerState& s) {
#if PS2X_HAS_FFMPEG
    if (!s.fmtCtx || !s.codecCtx || !s.frame || !s.pkt) return false;
    while (true) {
        int r = avcodec_receive_frame(s.codecCtx, s.frame);
        if (r == 0) {
            const int64_t pts = (s.frame->best_effort_timestamp != AV_NOPTS_VALUE)
                                    ? s.frame->best_effort_timestamp
                                    : s.frame->pts;
            if (pts != AV_NOPTS_VALUE) {
                s.curPtsSec = static_cast<double>(pts) * s.timeBase;
            } else {
                s.curPtsSec = (s.curPtsSec < 0.0) ? 0.0 : (s.curPtsSec + 1.0 / 30.0);
            }

            const int w = s.frame->width;
            const int h = s.frame->height;
            if (w > 0 && h > 0) {
                if (!s.swsCtx || s.width != w || s.height != h) {
                    if (s.swsCtx) sws_freeContext(s.swsCtx);
                    s.width = w;
                    s.height = h;
                    s.rgbaFrame.resize(static_cast<size_t>(w) * h * 4u);
                    s.swsCtx = sws_getContext(w, h, static_cast<AVPixelFormat>(s.frame->format),
                                              w, h, AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR,
                                              nullptr, nullptr, nullptr);
                }
                if (s.swsCtx) {
                    uint8_t* dstSlice[1] = { s.rgbaFrame.data() };
                    int dstStride[1] = { w * 4 };
                    sws_scale(s.swsCtx, s.frame->data, s.frame->linesize, 0, h, dstSlice, dstStride);
                    ++s.frameSerial;
                    return true;
                }
            }
            return false;
        }
        if (r == AVERROR_EOF) {
            s.eof = true;
            return false;
        }
        if (r != AVERROR(EAGAIN)) {
            s.eof = true;
            return false;
        }

        while (true) {
            int rr = av_read_frame(s.fmtCtx, s.pkt);
            if (rr < 0) {
                avcodec_send_packet(s.codecCtx, nullptr);
                break;
            }
            if (s.pkt->stream_index == s.videoStreamIdx) {
                avcodec_send_packet(s.codecCtx, s.pkt);
                av_packet_unref(s.pkt);
                break;
            }
            av_packet_unref(s.pkt);
        }
    }
#else
    (void)s;
    return false;
#endif
}

inline void setEnabled(bool en) {
    PlayerState& s = state();
    s.enabled.store(en, std::memory_order_release);
    if (!en) {
        std::lock_guard<std::mutex> lock(s.mtx);
        closeDecoderLocked(s);
    }
}

inline const std::vector<AfsSfdEntry>& getAfsIndexLocked(PlayerState& s, const std::string& afsPath) {
    const std::string key = toLowerAscii(afsPath);
    auto it = s.afsCache.find(key);
    if (it != s.afsCache.end()) return it->second;

    std::vector<AfsSfdEntry> list;
    std::ifstream f(afsPath, std::ios::binary);
    if (f.is_open()) {
        char magic[4]{};
        uint32_t count = 0;
        f.read(magic, 4);
        f.read(reinterpret_cast<char*>(&count), 4);
        if (f.good() && magic[0] == 'A' && magic[1] == 'F' && magic[2] == 'S' && magic[3] == '\0' &&
            count > 0u && count <= 8192u) {
            std::vector<std::pair<uint32_t, uint32_t>> rawEntries(count);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t off = 0, sz = 0;
                f.read(reinterpret_cast<char*>(&off), 4);
                f.read(reinterpret_cast<char*>(&sz), 4);
                rawEntries[i] = {off, sz};
            }
            uint32_t metaOff = 0, metaSz = 0;
            f.read(reinterpret_cast<char*>(&metaOff), 4);
            f.read(reinterpret_cast<char*>(&metaSz), 4);
            if (f.good() && metaOff > 0u && metaSz >= count * 48u) {
                f.seekg(metaOff, std::ios::beg);
                char rec[48]{};
                for (uint32_t i = 0; i < count; ++i) {
                    f.read(rec, 48);
                    if (!f.good()) break;
                    size_t nlen = 0;
                    while (nlen < 32u && rec[nlen] != '\0') ++nlen;
                    std::string name(rec, nlen);
                    const std::string low = toLowerAscii(name);
                    if (low.size() > 4u && low.substr(low.size() - 4u) == ".sfd") {
                        AfsSfdEntry e{};
                        e.startOff = rawEntries[i].first;
                        e.endOff = e.startOff + rawEntries[i].second;
                        e.stem = name.substr(0, name.size() - 4u);
                        list.push_back(std::move(e));
                    }
                }
            }
        }
    }
    std::sort(list.begin(), list.end(), [](const AfsSfdEntry& a, const AfsSfdEntry& b) {
        return a.startOff < b.startOff;
    });
    if (!list.empty()) {
        std::cout << "[HD-CUTSCENES] Indexado " << afsPath << ": " << list.size() << " videos .sfd\n";
    }
    return s.afsCache.emplace(key, std::move(list)).first->second;
}

inline void notifyAfsSectorRead(const char* afsPath, uint64_t byteOffset) {
    PlayerState& s = state();
    if (!s.enabled.load(std::memory_order_acquire) || !afsPath || !afsPath[0]) return;

    std::lock_guard<std::mutex> lock(s.mtx);
    const auto& list = getAfsIndexLocked(s, afsPath);
    if (list.empty()) return;

    // Busca binária do arquivo .sfd que contém byteOffset
    auto it = std::upper_bound(list.begin(), list.end(), byteOffset,
                               [](uint64_t off, const AfsSfdEntry& e) { return off < e.startOff; });
    if (it == list.begin()) return;
    --it;
    if (byteOffset < it->startOff || byteOffset >= it->endOff) return;

    const auto now = std::chrono::steady_clock::now();
    // Para o vídeo em loop do menu principal, o Sofdec faz pré-leitura do setor 0
    // antes do fim do loop atual — não reinicia o vídeo HD prematuramente!
    if (s.active && s.isTitleLoop && it->stem == s.lastSfdStem) {
        return;
    }
    // Novo vídeo detectado quando lê os primeiros 64 KB do .sfd (ou muda o stem)
    if (it->stem != s.lastSfdStem ||
        (byteOffset - it->startOff < 65536ull &&
         std::chrono::duration<double>(now - s.lastSfdTime).count() > 1.0)) {
        s.lastSfdStem = it->stem;
        s.lastSfdTime = now;
        s.lastSfdSeq.fetch_add(1u, std::memory_order_release);
    }
}

inline void notifySfdOpened(const char* rawPath) {
    if (!rawPath || !rawPath[0]) return;
    std::string p(rawPath);
    // Remove sufixo ";1" típico de CDVD ISO9660
    const size_t semi = p.find(';');
    if (semi != std::string::npos) p.resize(semi);
    const std::string low = toLowerAscii(p);
    if (low.size() < 4u || low.substr(low.size() - 4u) != ".sfd") return;

    const size_t slash = p.find_last_of("/\\:");
    std::string leaf = (slash == std::string::npos) ? p : p.substr(slash + 1u);
    if (leaf.size() > 4u) leaf.resize(leaf.size() - 4u); // remove ".sfd"

    PlayerState& s = state();
    std::lock_guard<std::mutex> lock(s.mtx);
    if (s.active && s.isTitleLoop && leaf == s.lastSfdStem) {
        return;
    }
    s.lastSfdStem = leaf;
    s.lastSfdTime = std::chrono::steady_clock::now();
    s.lastSfdSeq.fetch_add(1u, std::memory_order_release);
}

inline void startCutsceneLocked(PlayerState& s) {
    closeDecoderLocked(s);

#if PS2X_HAS_FFMPEG
    const std::filesystem::path mp4 = findMatchingMp4(s.lastSfdStem);
    if (mp4.empty()) {
        s.startedSfdSeq = s.lastSfdSeq.load(std::memory_order_acquire);
        return;
    }

    if (avformat_open_input(&s.fmtCtx, mp4.string().c_str(), nullptr, nullptr) < 0) {
        closeDecoderLocked(s);
        return;
    }
    if (avformat_find_stream_info(s.fmtCtx, nullptr) < 0) {
        closeDecoderLocked(s);
        return;
    }

    s.videoStreamIdx = -1;
    for (unsigned i = 0; i < s.fmtCtx->nb_streams; ++i) {
        if (s.fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            s.videoStreamIdx = static_cast<int>(i);
            break;
        }
    }
    if (s.videoStreamIdx < 0) {
        closeDecoderLocked(s);
        return;
    }

    AVStream* st = s.fmtCtx->streams[s.videoStreamIdx];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) {
        closeDecoderLocked(s);
        return;
    }

    s.codecCtx = avcodec_alloc_context3(dec);
    if (!s.codecCtx || avcodec_parameters_to_context(s.codecCtx, st->codecpar) < 0) {
        closeDecoderLocked(s);
        return;
    }
    // Decodificação multi-thread (essencial para HEVC 1080p manter 100% de sincronia)
    s.codecCtx->thread_count = 0;
    s.codecCtx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (avcodec_open2(s.codecCtx, dec, nullptr) < 0) {
        closeDecoderLocked(s);
        return;
    }

    s.timeBase = (st->time_base.den > 0) ? av_q2d(st->time_base) : (1.0 / 30.0);
    if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) {
        s.frameDurSec = av_q2d(av_inv_q(st->avg_frame_rate));
    } else if (st->r_frame_rate.num > 0 && st->r_frame_rate.den > 0) {
        s.frameDurSec = av_q2d(av_inv_q(st->r_frame_rate));
    } else {
        s.frameDurSec = 1.0 / 25.0;
    }
    if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
        s.durationSec = static_cast<double>(st->duration) * s.timeBase;
    } else if (s.fmtCtx->duration != AV_NOPTS_VALUE && s.fmtCtx->duration > 0) {
        s.durationSec = static_cast<double>(s.fmtCtx->duration) / static_cast<double>(AV_TIME_BASE);
    } else {
        s.durationSec = 0.0;
    }

    s.frame = av_frame_alloc();
    s.pkt = av_packet_alloc();
    s.pausedAccumSec = 0.0;
    s.paused = false;
    s.eof = false;
    s.curPtsSec = -1.0;

    if (decodeNextFrameLocked(s)) {
        const auto now = std::chrono::steady_clock::now();
        const uint64_t curSeq = s.lastSfdSeq.load(std::memory_order_acquire);
        // Alinha o relógio com o instante exato em que o IPU começou a decodificar este .sfd
        s.startTime = now;
        if (s.firstDecodeForSeq.load(std::memory_order_acquire) == curSeq) {
            const int64_t firstNs = s.firstDecodeTimeNs.load(std::memory_order_acquire);
            const auto firstTp = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(firstNs));
            const double delta = std::chrono::duration<double>(now - firstTp).count();
            if (delta >= 0.0 && delta <= 0.5) {
                s.startTime = firstTp;
            }
        }
        s.active = true;
        s.isTitleLoop = (toLowerAscii(s.lastSfdStem).find("title_lp") != std::string::npos);
        s.activeAnyVideo.store(true, std::memory_order_release);
        s.activeTitleLoop.store(s.isTitleLoop, std::memory_order_release);
        s.startedSfdSeq = curSeq;
        std::cout << "[HD-CUTSCENES] Reproduzindo HD" << (s.isTitleLoop ? " (Fundo Menu)" : "")
                  << ": " << mp4.string() << " (" << s.width << "x" << s.height
                  << ", dur=" << s.durationSec << "s)\n";
    } else {
        closeDecoderLocked(s);
    }
#endif
}

inline void startCutscene() {
    // A abertura do decoder agora ocorre na thread de renderização (ensureStartedLocked)
    // para nunca travar a thread EE/IPU/SPU2 nem desincronizar o áudio.
}

inline void onVideoDecodeActivity() {
    PlayerState& s = state();
    if (!s.enabled.load(std::memory_order_acquire)) return;

    // 100% lock-free: nunca bloqueia o IPU/EE durante decodificação HEVC!
    const int64_t nowNs = steadyNowNs();
    s.lastDecodeTimeNs.store(nowNs, std::memory_order_release);
    const uint64_t curSeq = s.lastSfdSeq.load(std::memory_order_acquire);
    if (curSeq != 0u && s.firstDecodeForSeq.load(std::memory_order_acquire) != curSeq) {
        s.firstDecodeTimeNs.store(nowNs, std::memory_order_release);
        s.firstDecodeForSeq.store(curSeq, std::memory_order_release);
    }
}

inline void stopCutscene() {
    PlayerState& s = state();
    std::lock_guard<std::mutex> lock(s.mtx);
    closeDecoderLocked(s);
    s.lastSfdStem.clear();
}

inline void ensureStartedLocked(PlayerState& s) {
    const uint64_t curSeq = s.lastSfdSeq.load(std::memory_order_acquire);
    if (curSeq == 0u || curSeq == s.startedSfdSeq || s.lastSfdStem.empty()) return;

    const int64_t nowNs = steadyNowNs();
    const int64_t lastDecNs = s.lastDecodeTimeNs.load(std::memory_order_acquire);
    if (lastDecNs == 0 || (nowNs - lastDecNs) > 450000000LL) return;

    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration<double>(now - s.lastSfdTime).count() < 15.0) {
        startCutsceneLocked(s);
    }
}

inline bool advanceAndFetchLocked(PlayerState& s, bool isPaused, std::vector<uint8_t>& outRgba, int& outW, int& outH, uint64_t& inOutSerial) {
    ensureStartedLocked(s);
    if (!s.active || s.width <= 0 || s.height <= 0 || s.rgbaFrame.empty()) return false;

    const auto now = std::chrono::steady_clock::now();
    if (!isPaused) {
        // Encerra automaticamente quando o IPU/MPEG para de decodificar (fim do vídeo ou Skip com Start)
        const int64_t nowNs = steadyNowNs();
        const int64_t lastDecNs = s.lastDecodeTimeNs.load(std::memory_order_acquire);
        if (lastDecNs > 0 && (nowNs - lastDecNs) > 450000000LL) {
            closeDecoderLocked(s);
            s.lastSfdStem.clear();
            return false;
        }
        if (s.eof) {
            if (s.isTitleLoop) {
#if PS2X_HAS_FFMPEG
                if (s.fmtCtx && s.codecCtx && s.videoStreamIdx >= 0) {
                    const double loopDur = (s.durationSec > 0.5)
                                               ? s.durationSec
                                               : std::max(0.5, s.curPtsSec + s.frameDurSec);
                    av_seek_frame(s.fmtCtx, s.videoStreamIdx, 0, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(s.codecCtx);
                    // Avança startTime pela duração exata do loop (zero drift acumulado com o áudio SPU2!)
                    s.startTime += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                        std::chrono::duration<double>(loopDur));
                    // Proteção caso tenha havido algum salto extremo
                    const double afterElapsed =
                        std::chrono::duration<double>(now - s.startTime).count() - s.pausedAccumSec;
                    if (afterElapsed < -0.5 || afterElapsed > loopDur) {
                        s.startTime = now;
                        s.pausedAccumSec = 0.0;
                    }
                    s.curPtsSec = -1.0;
                    s.eof = false;
                    decodeNextFrameLocked(s);
                }
#endif
            } else {
                closeDecoderLocked(s);
                s.lastSfdStem.clear();
                return false;
            }
        }
    }

    if (isPaused) {
        if (!s.paused) {
            s.paused = true;
            s.pauseStart = now;
        }
    } else {
        if (s.paused) {
            s.pausedAccumSec += std::chrono::duration<double>(now - s.pauseStart).count();
            s.paused = false;
        }
        const double elapsed = std::chrono::duration<double>(now - s.startTime).count() - s.pausedAccumSec;
        int guard = 0;
        while (!s.eof && s.curPtsSec < elapsed && guard < 8) {
            if (!decodeNextFrameLocked(s)) break;
            ++guard;
        }
    }

    outW = s.width;
    outH = s.height;
    if (inOutSerial != s.frameSerial || outRgba.size() != s.rgbaFrame.size()) {
        outRgba = s.rgbaFrame;
        inOutSerial = s.frameSerial;
    }
    return true;
}

inline bool fetchDisplayFrame(bool isPaused, std::vector<uint8_t>& outRgba, int& outW, int& outH, uint64_t& inOutSerial) {
    PlayerState& s = state();
    if (!s.enabled.load(std::memory_order_acquire)) return false;

    std::lock_guard<std::mutex> lock(s.mtx);
    ensureStartedLocked(s);
    if (!s.active || s.isTitleLoop) return false;
    return advanceAndFetchLocked(s, isPaused, outRgba, outW, outH, inOutSerial);
}

inline bool isAnyVideoActive() {
    PlayerState& s = state();
    return s.enabled.load(std::memory_order_acquire) &&
           s.activeAnyVideo.load(std::memory_order_acquire);
}

inline bool isTitleLoopActive() {
    PlayerState& s = state();
    return s.enabled.load(std::memory_order_acquire) &&
           s.activeTitleLoop.load(std::memory_order_acquire);
}

inline bool fetchTitleLoopFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH, uint64_t& inOutSerial) {
    PlayerState& s = state();
    if (!s.enabled.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(s.mtx);
    ensureStartedLocked(s);
    if (!s.active || !s.isTitleLoop) return false;
    return advanceAndFetchLocked(s, false, outRgba, outW, outH, inOutSerial);
}

} // namespace ps2x_hd_video
