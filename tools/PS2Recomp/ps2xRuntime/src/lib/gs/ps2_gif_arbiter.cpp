#include "runtime/gs/ps2_gif_arbiter.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

extern std::atomic<uint64_t> g_eeGifDrainNs;
static inline bool eeStatsEnabledGif() {
    static const bool enabled = (std::getenv("PS2X_GS_STATS") != nullptr);
    return enabled;
}

GifArbiter::GifArbiter(ProcessPacketFn processFn)
    : m_processFn(std::move(processFn))
{
}

bool GifArbiter::isImagePacket(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return false;

    uint64_t tagLo = 0;
    std::memcpy(&tagLo, data, sizeof(tagLo));
    const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
    // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
    return flg == 2u || flg == 3u;
}

namespace
{
    thread_local std::vector<std::vector<uint8_t>> g_gifPacketPool;
}

void GifArbiter::submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    if (!g_gifPacketPool.empty())
    {
        pkt.data = std::move(g_gifPacketPool.back());
        g_gifPacketPool.pop_back();
    }
    pkt.data.resize(sizeBytes);
    std::memcpy(pkt.data.data(), data, sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::drain()
{
    if (!m_processFn || m_queue.empty())
        return;

    const bool eeStats = eeStatsEnabledGif();
    const auto eeT0 = eeStats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct GifScopeTimer {
        bool on;
        std::chrono::steady_clock::time_point t0;
        ~GifScopeTimer() {
            if (on) {
                const uint64_t ns = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                g_eeGifDrainNs.fetch_add(ns, std::memory_order_relaxed);
            }
        }
    } gifTimer{eeStats, eeT0};

    if (m_queue.size() > 1u)
    {
        bool needsSort = false;
        const GifPathId firstPath = m_queue[0].pathId;
        for (size_t i = 1; i < m_queue.size(); ++i)
        {
            if (m_queue[i].pathId != firstPath || m_queue[i].path2DirectHl || m_queue[i].path3Image)
            {
                needsSort = true;
                break;
            }
        }
        if (needsSort)
        {
            std::stable_sort(m_queue.begin(), m_queue.end(),
                             [](const GifArbiterPacket &a, const GifArbiterPacket &b)
                             {
                                 // DIRECTHL cannot preempt PATH3 IMAGE transfers.
                                 if (a.path2DirectHl != b.path2DirectHl || a.path3Image != b.path3Image)
                                 {
                                     if (a.path3Image && b.path2DirectHl)
                                         return true;
                                     if (a.path2DirectHl && b.path3Image)
                                         return false;
                                 }
                                 return pathPriority(a.pathId) < pathPriority(b.pathId);
                             });
        }
    }

    for (size_t i = 0; i < m_queue.size(); ++i)
    {
        auto &pkt = m_queue[i];
        if (!pkt.data.empty())
        {
            m_processFn(pkt.data.data(), static_cast<uint32_t>(pkt.data.size()));
            if (g_gifPacketPool.size() < 4096u)
            {
                pkt.data.clear();
                g_gifPacketPool.push_back(std::move(pkt.data));
            }
        }
    }
    m_queue.clear();
}

uint8_t GifArbiter::pathPriority(GifPathId id)
{
    return static_cast<uint8_t>(id);
}
