#pragma once

#include "gs_xbox_icons_data.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace gs_kb_icons
{
    struct KeyboardIconState
    {
        int mode = 0; // 0=PlayStation, 1=Xbox, 2=Keyboard
        std::string tri = "V";
        std::string sq = "Z";
        std::string cir = "C";
        std::string cross = "X";
        std::string start = "ENT";
        std::string sel = "TAB";
        std::string l1 = "Q";
        std::string r1 = "E";
        std::string r2 = "SHF";
    };

    inline std::mutex g_kbMutex;
    inline KeyboardIconState g_kbState;
    inline std::atomic<uint64_t> g_kbGen{1u};

    inline const uint8_t *glyph5x7(char ch, int &outW)
    {
        static constexpr uint8_t kSpace[7] = {0,0,0,0,0,0,0};
        static constexpr uint8_t kA[7] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
        static constexpr uint8_t kB[7] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
        static constexpr uint8_t kC[7] = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E};
        static constexpr uint8_t kD[7] = {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C};
        static constexpr uint8_t kE[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
        static constexpr uint8_t kF[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
        static constexpr uint8_t kG[7] = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0E};
        static constexpr uint8_t kH[7] = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11};
        static constexpr uint8_t kI[7] = {0x07,0x02,0x02,0x02,0x02,0x02,0x07};
        static constexpr uint8_t kJ[7] = {0x07,0x02,0x02,0x02,0x12,0x12,0x0C};
        static constexpr uint8_t kK[7] = {0x11,0x12,0x14,0x18,0x14,0x12,0x11};
        static constexpr uint8_t kL[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
        static constexpr uint8_t kM[7] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
        static constexpr uint8_t kN[7] = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
        static constexpr uint8_t kO[7] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
        static constexpr uint8_t kP[7] = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
        static constexpr uint8_t kQ[7] = {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D};
        static constexpr uint8_t kR[7] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
        static constexpr uint8_t kS[7] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
        static constexpr uint8_t kT[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
        static constexpr uint8_t kU[7] = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E};
        static constexpr uint8_t kV[7] = {0x11,0x11,0x11,0x11,0x11,0x0A,0x04};
        static constexpr uint8_t kW[7] = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11};
        static constexpr uint8_t kX[7] = {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11};
        static constexpr uint8_t kY[7] = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04};
        static constexpr uint8_t kZ[7] = {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F};
        static constexpr uint8_t k0[7] = {0x0E,0x13,0x15,0x15,0x19,0x11,0x0E};
        static constexpr uint8_t k1[7] = {0x02,0x06,0x02,0x02,0x02,0x02,0x07};
        static constexpr uint8_t k2[7] = {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F};
        static constexpr uint8_t k3[7] = {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E};
        static constexpr uint8_t k4[7] = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02};
        static constexpr uint8_t k5[7] = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E};
        static constexpr uint8_t k6[7] = {0x0E,0x10,0x1E,0x11,0x11,0x11,0x0E};
        static constexpr uint8_t k7[7] = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08};
        static constexpr uint8_t k8[7] = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E};
        static constexpr uint8_t k9[7] = {0x0E,0x11,0x11,0x0F,0x01,0x01,0x0E};

        const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        outW = 5;
        switch (u)
        {
        case 'A': return kA; case 'B': return kB; case 'C': return kC; case 'D': return kD;
        case 'E': return kE; case 'F': return kF; case 'G': return kG; case 'H': return kH;
        case 'I': outW = 3; return kI;
        case 'J': return kJ; case 'K': return kK; case 'L': return kL; case 'M': return kM;
        case 'N': return kN; case 'O': return kO; case 'P': return kP; case 'Q': return kQ;
        case 'R': return kR; case 'S': return kS; case 'T': return kT; case 'U': return kU;
        case 'V': return kV; case 'W': return kW; case 'X': return kX; case 'Y': return kY;
        case 'Z': return kZ;
        case '0': return k0;
        case '1': outW = 3; return k1;
        case '2': return k2; case '3': return k3; case '4': return k4; case '5': return k5;
        case '6': return k6; case '7': return k7; case '8': return k8; case '9': return k9;
        default: outW = 3; return kSpace;
        }
    }

    inline uint32_t packPs2Rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0x80u)
    {
        return static_cast<uint32_t>(r) |
               (static_cast<uint32_t>(g) << 8u) |
               (static_cast<uint32_t>(b) << 16u) |
               (static_cast<uint32_t>(a) << 24u);
    }

    // Writes using PNG-oriented coordinates (y=0 at top), flipping to PS2 VRAM order (vramY = h - 1 - pngY)
    inline void putPngPx(uint32_t *rgba, uint32_t w, uint32_t h, int px, int py, uint32_t col)
    {
        if (px < 0 || py < 0 || static_cast<uint32_t>(px) >= w || static_cast<uint32_t>(py) >= h)
            return;
        const uint32_t vramY = (h - 1u) - static_cast<uint32_t>(py);
        rgba[vramY * w + static_cast<uint32_t>(px)] = col;
    }

    inline void clearPngRect(uint32_t *rgba, uint32_t w, uint32_t h, int x0, int y0, int rw, int rh, uint32_t fillCol = 0u)
    {
        for (int y = 0; y < rh; ++y)
            for (int x = 0; x < rw; ++x)
                putPngPx(rgba, w, h, x0 + x, y0 + y, fillCol);
    }

    inline void drawKeycapPng(uint32_t *rgba, uint32_t w, uint32_t h,
                              int x0, int y0, int kw, int kh,
                              const std::string &label,
                              uint8_t ar, uint8_t ag, uint8_t ab)
    {
        for (int y = 0; y < kh; ++y)
        {
            for (int x = 0; x < kw; ++x)
            {
                if ((x == 0 || x == kw - 1) && (y == 0 || y == kh - 1))
                    continue;
                uint32_t c = 0u;
                if (x == 0 || x == kw - 1 || y == 0 || y == kh - 1)
                    c = packPs2Rgba(12, 14, 18, 0x80u);
                else if (y == 1)
                    c = packPs2Rgba(195, 205, 220, 0x80u);
                else if (y == kh - 2)
                    c = packPs2Rgba(42, 46, 56, 0x80u);
                else if (x == 1 || x == kw - 2)
                    c = packPs2Rgba(95, 102, 116, 0x80u);
                else
                {
                    const float t = static_cast<float>(y) / static_cast<float>(std::max(1, kh - 1));
                    const uint8_t v = static_cast<uint8_t>(std::clamp(static_cast<int>(148.0f - t * 62.0f), 0, 255));
                    c = packPs2Rgba(v, static_cast<uint8_t>(std::min(255, static_cast<int>(v * 1.02f))),
                                    static_cast<uint8_t>(std::min(255, static_cast<int>(v * 1.08f))), 0x80u);
                }
                putPngPx(rgba, w, h, x0 + x, y0 + y, c);
            }
        }

        // Measure label (clamped to fit keycap width)
        std::string txt = label.empty() ? "?" : label;
        if (kw <= 20 && txt.size() > 2u) txt.resize(2u);
        if (kw > 20 && txt.size() > 3u) txt.resize(3u);

        int totalW = 0;
        for (size_t i = 0; i < txt.size(); ++i)
        {
            int gw = 5;
            (void)glyph5x7(txt[i], gw);
            totalW += gw + (i > 0u ? 1 : 0);
        }
        int cx = x0 + (kw - totalW) / 2;
        const int cy = y0 + (kh - 7) / 2;
        const uint32_t shadowCol = packPs2Rgba(10, 12, 16, 0x80u);
        const uint32_t fgCol = packPs2Rgba(ar, ag, ab, 0x80u);

        for (char ch : txt)
        {
            int gw = 5;
            const uint8_t *rows = glyph5x7(ch, gw);
            for (int gy = 0; gy < 7; ++gy)
            {
                for (int gx = 0; gx < gw; ++gx)
                {
                    if ((rows[gy] >> (gw - 1 - gx)) & 1u)
                        putPngPx(rgba, w, h, cx + gx + 1, cy + gy + 1, shadowCol);
                }
            }
            for (int gy = 0; gy < 7; ++gy)
            {
                for (int gx = 0; gx < gw; ++gx)
                {
                    if ((rows[gy] >> (gw - 1 - gx)) & 1u)
                        putPngPx(rgba, w, h, cx + gx, cy + gy, fgCol);
                }
            }
            cx += gw + 1;
        }
    }

    inline bool hasColorInPngBox(const uint32_t *rgba, uint32_t w, uint32_t h,
                                 int x0, int y0, int rw, int rh,
                                 bool wantGreen, bool wantBlue)
    {
        int hits = 0;
        for (int y = y0; y < y0 + rh; ++y)
        {
            if (y < 0 || static_cast<uint32_t>(y) >= h) continue;
            const uint32_t vramY = (h - 1u) - static_cast<uint32_t>(y);
            for (int x = x0; x < x0 + rw; ++x)
            {
                if (x < 0 || static_cast<uint32_t>(x) >= w) continue;
                const uint32_t px = rgba[vramY * w + static_cast<uint32_t>(x)];
                const int r = static_cast<int>(px & 0xFFu);
                const int g = static_cast<int>((px >> 8u) & 0xFFu);
                const int b = static_cast<int>((px >> 16u) & 0xFFu);
                const int a = static_cast<int>((px >> 24u) & 0xFFu);
                if (a < 20) continue;
                if (wantGreen && g > r + 40 && g > b + 30) ++hits;
                if (wantBlue && b > r + 40 && b > g + 10) ++hits;
            }
        }
        return hits >= 6;
    }

    inline void blitPngRect(uint32_t *rgba, uint32_t w, uint32_t h,
                            int x0, int y0, uint32_t sw, uint32_t sh, const uint32_t *srcPixels)
    {
        for (uint32_t y = 0; y < sh; ++y)
            for (uint32_t x = 0; x < sw; ++x)
                putPngPx(rgba, w, h, x0 + static_cast<int>(x), y0 + static_cast<int>(y), srcPixels[y * sw + x]);
    }

    inline void patchKeyboardIconsIfMatched(uint32_t *rgba, uint32_t w, uint32_t h)
    {
        if (!rgba) return;
        if (!((w == 256u && h == 512u) || (w == 128u && h == 128u)))
            return;

        KeyboardIconState st;
        {
            std::lock_guard<std::mutex> lk(g_kbMutex);
            if (st.mode == 0 && g_kbState.mode == 0) return;
            st = g_kbState;
        }
        if (st.mode == 0) return;

        if (w == 256u && h == 512u)
        {
            // Verify PS2 green Triangle + blue Cross signature in bottom-right button area (language-independent!)
            if (!hasColorInPngBox(rgba, w, h, 174, 360, 18, 18, true, false) ||
                !hasColorInPngBox(rgba, w, h, 236, 360, 18, 18, false, true))
                return;

            if (st.mode == 1) // Xbox
            {
                blitPngRect(rgba, w, h, 172, 358, gs_xbox_icons::kXboxIngameSheetW, gs_xbox_icons::kXboxIngameSheetH, gs_xbox_icons::kXboxIngameSheetPixels);
                blitPngRect(rgba, w, h, 96, 390, gs_xbox_icons::kXboxRTW, gs_xbox_icons::kXboxRTH, gs_xbox_icons::kXboxRTPixels);
                return;
            }

            // Keyboard mode (st.mode == 2): patch ONLY the button regions (preserving LOADING... and language text)
            clearPngRect(rgba, w, h, 172, 358, 84, 64, 0u);
            drawKeycapPng(rgba, w, h, 173, 360, 19, 19, st.tri,   120, 255, 155);
            drawKeycapPng(rgba, w, h, 194, 360, 19, 19, st.sq,    255, 150, 210);
            drawKeycapPng(rgba, w, h, 215, 360, 19, 19, st.cir,   255, 130, 120);
            drawKeycapPng(rgba, w, h, 236, 360, 19, 19, st.cross, 115, 205, 255);
            drawKeycapPng(rgba, w, h, 174, 381, 38, 18, st.start, 240, 245, 255);
            drawKeycapPng(rgba, w, h, 216, 381, 38, 18, st.sel,   240, 245, 255);
            drawKeycapPng(rgba, w, h, 174, 401, 38, 18, st.l1,    240, 245, 255);
            drawKeycapPng(rgba, w, h, 216, 401, 38, 18, st.r1,    240, 245, 255);

            // R2 button at (96, 390, 40x24)
            clearPngRect(rgba, w, h, 96, 390, 40, 24, 0u);
            drawKeycapPng(rgba, w, h, 98, 392, 36, 20, st.r2, 240, 245, 255);
        }
        else if (w == 128u && h == 128u)
        {
            // Verify PS2 green Triangle + blue Cross signature in menu face buttons (left of EXIT)
            if (!hasColorInPngBox(rgba, w, h, 8, 6, 18, 20, true, false) ||
                !hasColorInPngBox(rgba, w, h, 56, 6, 18, 20, false, true))
                return;

            if (st.mode == 1) // Xbox
            {
                blitPngRect(rgba, w, h, 4, 2, gs_xbox_icons::kXboxMenuFaceW, gs_xbox_icons::kXboxMenuFaceH, gs_xbox_icons::kXboxMenuFacePixels);
                return;
            }

            // Keyboard mode: patch ONLY the 4 face buttons (preserving EXIT text untouched)
            clearPngRect(rgba, w, h, 6, 4, 68, 24, packPs2Rgba(0, 0, 0, 0x80u));
            drawKeycapPng(rgba, w, h,  7, 7, 16, 18, st.tri,   120, 255, 155);
            drawKeycapPng(rgba, w, h, 24, 7, 16, 18, st.sq,    255, 150, 210);
            drawKeycapPng(rgba, w, h, 41, 7, 16, 18, st.cir,   255, 130, 120);
            drawKeycapPng(rgba, w, h, 58, 7, 16, 18, st.cross, 115, 205, 255);
        }
    }
}

void ps2xSetKeyboardIcons(int iconMode,
                          const char *tri, const char *sq, const char *cir, const char *cross,
                          const char *start, const char *sel, const char *l1, const char *r1, const char *r2)
{
    std::lock_guard<std::mutex> lk(gs_kb_icons::g_kbMutex);
    gs_kb_icons::KeyboardIconState next;
    next.mode = std::clamp(iconMode, 0, 2);
    if (tri)   next.tri = tri;
    if (sq)    next.sq = sq;
    if (cir)   next.cir = cir;
    if (cross) next.cross = cross;
    if (start) next.start = start;
    if (sel)   next.sel = sel;
    if (l1)    next.l1 = l1;
    if (r1)    next.r1 = r1;
    if (r2)    next.r2 = r2;

    const auto &cur = gs_kb_icons::g_kbState;
    if (cur.mode != next.mode || cur.tri != next.tri || cur.sq != next.sq ||
        cur.cir != next.cir || cur.cross != next.cross || cur.start != next.start ||
        cur.sel != next.sel || cur.l1 != next.l1 || cur.r1 != next.r1 || cur.r2 != next.r2)
    {
        gs_kb_icons::g_kbState = std::move(next);
        gs_kb_icons::g_kbGen.fetch_add(1u, std::memory_order_release);
    }
}
