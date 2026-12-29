#if defined(_WIN32)

#include "gs_d3d11_backend.h"
#include "gs_keyboard_icons.h"
#include "runtime/ps2_memory.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_memory.h"

#include <d3d11.h>
#include "gs_hd_textures.h"

extern bool ps2xHdTitleLoopIsActive();

static std::atomic<float> g_gameHudScale{1.0f};

void gsD3d11SetGameHudScale(float scale)
{
    g_gameHudScale.store(std::clamp(scale, 0.50f, 1.25f), std::memory_order_release);
}

void gsD3d11SetHdTextures(bool enabled)
{
    gs_hd_tex::setEnabled(enabled);
}

void gsD3d11ReloadHdTextures()
{
    gs_hd_tex::forceReload();
}
#include <d3dcompiler.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")

using namespace GSInternal;

namespace
{
    constexpr uint32_t kDefaultRtW = 640u;
    constexpr uint32_t kDefaultRtH = 512u;
    constexpr uint32_t kPageSize = 8192u;
    constexpr uint32_t kPageCount = 512u;

    struct L2CachedTex
    {
        ID3D11Texture2D *tex = nullptr;
        ID3D11ShaderResourceView *srv = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t lastUsedFrame = 0;
        bool pendingHd = false;
        bool isHd = false;
        uint64_t pendingHdVer = 0;
        gs_hd_tex::PairKey pendingHdKey{};
    };

    struct L1TexSlot
    {
        uint64_t vramGen = 0;
        uint64_t clutGen = 0;
        uint64_t contentKey = 0;
        ID3D11ShaderResourceView *srv = nullptr;
    };

    struct BackendFastState
    {
        std::unordered_map<uint64_t, L2CachedTex> l2Tex;
        std::unordered_map<uint64_t, L1TexSlot> l1Tex;
        uint64_t hdUploadBudgetFrame = UINT64_MAX;
        uint32_t hdUploadsThisFrame = 0;
        size_t hdUploadBytesThisFrame = 0;
        size_t vbCursor = 0;
        bool pipelineBound = false;
        bool hasLastCb = false;
        uint32_t lastCbWords[32]{};
        ID3D11RenderTargetView *lastRtv = nullptr;
        ID3D11DepthStencilView *lastDsv = nullptr;
        ID3D11BlendState *lastBlend = nullptr;
        ID3D11DepthStencilState *lastDepth = nullptr;
        uint8_t lastFix = 0xFFu;
        uint32_t lastVpW = 0, lastVpH = 0;
        LONG lastScL = -1, lastScT = -1, lastScR = -1, lastScB = -1;
    };

    std::unordered_map<const GSD3D11Backend *, BackendFastState> &fastStates()
    {
        static std::unordered_map<const GSD3D11Backend *, BackendFastState> s_map;
        return s_map;
    }

#if !defined(AB_RELEASE_NO_DEV_CONSOLE)
    std::atomic<GSD3D11Backend *> g_activeD3D11Backend{nullptr};
    std::atomic<bool> g_d3d11ForceVramReload{false};
#endif

    inline uint64_t hashVramSpanFast(const uint8_t *vram, uint32_t vramSize, uint32_t baseByte, uint32_t spanBytes)
    {
        if (!vram || vramSize == 0u || spanBytes == 0u)
            return 0ull;
        const uint32_t mask = vramSize - 1u;
        uint32_t start = baseByte & mask;
        uint32_t rem = std::min<uint32_t>(spanBytes, vramSize);
        uint64_t h = 0x9e3779b97f4a7c15ull ^ spanBytes;
        while (rem > 0u)
        {
            const uint32_t chunk = std::min<uint32_t>(rem, vramSize - start);
            const uint8_t *p = vram + start;
            const uint32_t n64 = chunk >> 3u;
            const uint64_t *p64 = reinterpret_cast<const uint64_t *>(p);
            for (uint32_t i = 0u; i < n64; ++i)
            {
                h ^= p64[i];
                h *= 0xbf58476d1ce4e5b9ull;
                h ^= (h >> 31u);
            }
            for (uint32_t i = (n64 << 3u); i < chunk; ++i)
            {
                h ^= p[i];
                h *= 0x100000001b3ull;
            }
            start = (start + chunk) & mask;
            rem -= chunk;
        }
        return h;
    }

    inline uint32_t computeTexSpanBytes(uint32_t tbw, uint32_t psm, uint32_t w, uint32_t h, uint32_t vramSize)
    {
        const uint32_t stride = std::max<uint32_t>(std::max<uint32_t>(tbw, 1u) * 64u, w);
        const uint32_t hh = std::max<uint32_t>(h, 1u);
        uint32_t bytes = 0u;
        if (psm == GS_PSM_CT32 || psm == GS_PSM_CT24 || psm == GS_PSM_Z32 || psm == GS_PSM_Z24 ||
            psm == GS_PSM_T8H || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH)
            bytes = stride * hh * 4u;
        else if (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S)
            bytes = stride * hh * 2u;
        else if (psm == GS_PSM_T8)
            bytes = stride * hh + 8192u;
        else
            bytes = (stride * hh) / 2u + 8192u;
        return std::min<uint32_t>(bytes, vramSize ? vramSize : 4194304u);
    }

    uint32_t readVramPsm(uint32_t psm, const uint8_t *vram, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
    {
        using namespace GSMem;
        u8 *mem = const_cast<u8 *>(vram);
        switch (psm & 0x3Fu)
        {
        case GS_PSM_CT32:  return ReadCT32(mem, bp, bw, x, y);
        case GS_PSM_CT24:  return ReadCT24(mem, bp, bw, x, y);
        case GS_PSM_CT16:  return ReadCT16(mem, bp, bw, x, y);
        case GS_PSM_CT16S: return ReadCT16S(mem, bp, bw, x, y);
        case GS_PSM_T8:    return ReadP8(mem, bp, bw, x, y);
        case GS_PSM_T8H:   return ReadP8H(mem, bp, bw, x, y);
        case GS_PSM_T4:    return ReadP4(mem, bp, bw, x, y);
        case GS_PSM_T4HH:  return ReadP4HH(mem, bp, bw, x, y);
        case GS_PSM_T4HL:  return ReadP4HL(mem, bp, bw, x, y);
        case GS_PSM_Z32:   return ReadZ32(mem, bp, bw, x, y);
        case GS_PSM_Z24:   return ReadZ24(mem, bp, bw, x, y);
        case GS_PSM_Z16:   return ReadZ16(mem, bp, bw, x, y);
        case GS_PSM_Z16S:  return ReadZ16S(mem, bp, bw, x, y);
        default:           return 0u;
        }
    }

    void writeVramPsm(uint32_t psm, uint8_t *vram, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
    {
        using namespace GSMem;
        switch (psm & 0x3Fu)
        {
        case GS_PSM_CT32:  WriteCT32(vram, bp, bw, x, y, value); break;
        case GS_PSM_CT24:  WriteCT24(vram, bp, bw, x, y, value); break;
        case GS_PSM_CT16:  WriteCT16(vram, bp, bw, x, y, value); break;
        case GS_PSM_CT16S: WriteCT16S(vram, bp, bw, x, y, value); break;
        case GS_PSM_T8:    WriteP8(vram, bp, bw, x, y, value); break;
        case GS_PSM_T8H:   WriteP8H(vram, bp, bw, x, y, value); break;
        case GS_PSM_T4:    WriteP4(vram, bp, bw, x, y, value); break;
        case GS_PSM_T4HH:  WriteP4HH(vram, bp, bw, x, y, value); break;
        case GS_PSM_T4HL:  WriteP4HL(vram, bp, bw, x, y, value); break;
        case GS_PSM_Z32:   WriteZ32(vram, bp, bw, x, y, value); break;
        case GS_PSM_Z24:   WriteZ24(vram, bp, bw, x, y, value); break;
        case GS_PSM_Z16:   WriteZ16(vram, bp, bw, x, y, value); break;
        case GS_PSM_Z16S:  WriteZ16S(vram, bp, bw, x, y, value); break;
        default: break;
        }
    }

    bool gpuStatsEnabled()
    {
        static const bool s_on = []() {
            const char *v = std::getenv("PS2X_GS_STATS");
            return v && v[0] && v[0] != '0';
        }();
        return s_on;
    }

    uint32_t swizzleClutIndexCSM1(uint32_t index)
    {
        return (index & 0xE7u) | ((index & 0x08u) << 1) | ((index & 0x10u) >> 1);
    }

    uint32_t rgba5551ToRgba8888(uint32_t c)
    {
        const uint32_t r = ((c & 0x1Fu) << 3) | ((c & 0x1Fu) >> 2);
        const uint32_t g = (((c >> 5) & 0x1Fu) << 3) | (((c >> 5) & 0x1Fu) >> 2);
        const uint32_t b = (((c >> 10) & 0x1Fu) << 3) | (((c >> 10) & 0x1Fu) >> 2);
        const uint32_t a = (c & 0x8000u) ? 0x80u : 0x00u;
        return r | (g << 8) | (b << 16) | (a << 24);
    }

    bool isIndexedPsm(uint32_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T4 || psm == GS_PSM_T8H ||
               psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }

    double zScaleForPsm(uint8_t zpsm)
    {
        switch (zpsm)
        {
        case GS_PSM_Z32:
            return 1.0 / 4294967295.0;
        case GS_PSM_Z24:
            return 1.0 / 16777215.0;
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return 1.0 / 65535.0;
        default:
            return 1.0 / 4294967295.0;
        }
    }

    uint32_t bytesPerPixelApprox(uint32_t psm)
    {
        switch (psm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
        case GS_PSM_CT24:
        case GS_PSM_Z24:
            return 4;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return 2;
        default:
            return 1;
        }
    }

    struct alignas(16) DrawConstants
    {
        float rtW, rtH, texW, texH;
        float fogR, fogG, fogB, pad0;
        uint32_t tme, fst, fge, linear;
        uint32_t tfx, tcc, wrapU, wrapV;
        uint32_t minU, maxU, minV, maxV;
        uint32_t ate, atst, aref, isSelfAlias;
        float alphaFix, anisoLevel, uvScale, pad3;
    };

    const char *kVSCode = R"(
cbuffer DrawCB : register(b0)
{
    float4 rtTex;
    float4 fogCol;
    uint4 flags0;
    uint4 flags1;
    uint4 clampReg;
    uint4 testReg;
    float4 misc;
};

struct VSIn
{
    float3 pos : POSITION;
    float4 col : COLOR0;
    float3 stq : TEXCOORD0;
    float  fog : TEXCOORD1;
};

struct VSOut
{
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float3 stq : TEXCOORD0;
    float  fog : TEXCOORD1;
};

VSOut main(VSIn v)
{
    VSOut o;
    float ndcX = (v.pos.x / rtTex.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (v.pos.y / rtTex.y) * 2.0;
    o.pos = float4(ndcX, ndcY, saturate(v.pos.z), 1.0);
    o.col = v.col;
    o.stq = v.stq;
    o.fog = v.fog;
    return o;
}
)";

    const char *kPSCode = R"(
Texture2D tex0 : register(t0);

cbuffer DrawCB : register(b0)
{
    float4 rtTex;     // x=rtW, y=rtH, z=texW, w=texH
    float4 fogCol;    // rgb
    uint4 flags0;     // x=tme, y=fst, z=fge, w=linear
    uint4 flags1;     // x=tfx, y=tcc, z=wrapU, w=wrapV
    uint4 clampReg;   // x=minU, y=maxU, z=minV, w=maxV
    uint4 testReg;    // x=ate, y=atst, z=aref, w=isSelfAlias
    float4 misc;
};

struct PSIn
{
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float3 stq : TEXCOORD0;
    float  fog : TEXCOORD1;
};

int wrapCoord(int c, int sz, uint mode, uint rmin, uint rmax)
{
    if (mode == 0u) return c & (sz - 1);
    if (mode == 1u) return clamp(c, 0, sz - 1);
    if (mode == 2u) return clamp(c, (int)rmin, (int)rmax);
    return (c & (int)rmin) | (int)rmax;
}

float4 fetchTexBilinear(float u, float v, int tw, int th)
{
    float su = u - 0.5;
    float sv = v - 0.5;
    int u0 = (int)floor(su);
    int v0 = (int)floor(sv);
    float fx = su - (float)u0;
    float fy = sv - (float)v0;
    int iu0 = wrapCoord(u0, tw, flags1.z, clampReg.x, clampReg.y);
    int iu1 = wrapCoord(u0 + 1, tw, flags1.z, clampReg.x, clampReg.y);
    int iv0 = wrapCoord(v0, th, flags1.w, clampReg.z, clampReg.w);
    int iv1 = wrapCoord(v0 + 1, th, flags1.w, clampReg.z, clampReg.w);
    uint rw, rh;
    tex0.GetDimensions(rw, rh);
    int maxX = max((int)rw - 1, 0);
    int maxY = max((int)rh - 1, 0);
    float4 c00 = tex0.Load(int3(clamp(iu0, 0, maxX), clamp(iv0, 0, maxY), 0));
    float4 c10 = tex0.Load(int3(clamp(iu1, 0, maxX), clamp(iv0, 0, maxY), 0));
    float4 c01 = tex0.Load(int3(clamp(iu0, 0, maxX), clamp(iv1, 0, maxY), 0));
    float4 c11 = tex0.Load(int3(clamp(iu1, 0, maxX), clamp(iv1, 0, maxY), 0));
    return lerp(lerp(c00, c10, fx), lerp(c01, c11, fx), fy);
}

float wrapFloat(float c, int sz, uint mode, uint rmin, uint rmax)
{
    if (mode == 0u) return c - floor(c / (float)sz) * (float)sz;
    if (mode == 1u) return clamp(c, 0.0, (float)sz - 0.001);
    if (mode == 2u) return clamp(c, (float)rmin, (float)rmax + 0.999);
    float fi = floor(c);
    float fr = c - fi;
    int ic = ((int)fi & (int)rmin) | (int)rmax;
    return (float)ic + fr;
}

float4 fetchTex(float u, float v)
{
    int tw = max((int)rtTex.z, 1);
    int th = max((int)rtTex.w, 1);
    uint rw, rh;
    tex0.GetDimensions(rw, rh);
    if ((int)rw > tw || (int)rh > th)
    {
        float scaleX = (float)rw / (float)tw;
        float scaleY = (float)rh / (float)th;
        float wu = wrapFloat(u, tw, flags1.z, clampReg.x, clampReg.y) * scaleX;
        float wv = wrapFloat(v, th, flags1.w, clampReg.z, clampReg.w) * scaleY;
        float su = wu - 0.5;
        float sv = wv - 0.5;
        int u0 = (int)floor(su);
        int v0 = (int)floor(sv);
        float fx = su - (float)u0;
        float fy = sv - (float)v0;
        int irw = (int)rw;
        int irh = (int)rh;
        int maxX = max(irw - 1, 0);
        int maxY = max(irh - 1, 0);
        int iu0 = (flags1.z == 0u) ? ((u0 % irw + irw) % irw) : clamp(u0, 0, maxX);
        int iu1 = (flags1.z == 0u) ? (((u0 + 1) % irw + irw) % irw) : clamp(u0 + 1, 0, maxX);
        int iv0 = (flags1.w == 0u) ? ((v0 % irh + irh) % irh) : clamp(v0, 0, maxY);
        int iv1 = (flags1.w == 0u) ? (((v0 + 1) % irh + irh) % irh) : clamp(v0 + 1, 0, maxY);
        float4 c00 = tex0.Load(int3(iu0, iv0, 0));
        float4 c10 = tex0.Load(int3(iu1, iv0, 0));
        float4 c01 = tex0.Load(int3(iu0, iv1, 0));
        float4 c11 = tex0.Load(int3(iu1, iv1, 0));
        return lerp(lerp(c00, c10, fx), lerp(c01, c11, fx), fy);
    }
    if (flags0.w == 0u)
    {
        int iu = wrapCoord((int)u, tw, flags1.z, clampReg.x, clampReg.y);
        int iv = wrapCoord((int)v, th, flags1.w, clampReg.z, clampReg.w);
        return tex0.Load(int3(clamp(iu, 0, max((int)rw - 1, 0)), clamp(iv, 0, max((int)rh - 1, 0)), 0));
    }
    int maxAniso = (int)misc.y;
    if (maxAniso > 1)
    {
        float2 dx = ddx(float2(u, v));
        float2 dy = ddy(float2(u, v));
        float lx = length(dx);
        float ly = length(dy);
        float majorLen = max(lx, ly);
        float minorLen = max(min(lx, ly), 0.25);
        float ratio = majorLen / minorLen;
        if (ratio > 1.25 && majorLen > 1.0)
        {
            int taps = clamp((int)ceil(ratio), 2, maxAniso);
            float2 axis = (lx >= ly) ? dx : dy;
            float4 accum = float4(0.0, 0.0, 0.0, 0.0);
            float invTaps = 1.0 / (float)taps;
            [loop]
            for (int i = 0; i < taps; ++i)
            {
                float t = (((float)i + 0.5) * invTaps) - 0.5;
                float2 p = float2(u, v) + axis * t;
                accum += fetchTexBilinear(p.x, p.y, tw, th);
            }
            return accum * invTaps;
        }
    }
    return fetchTexBilinear(u, v, tw, th);
}

float4 main(PSIn p) : SV_TARGET
{
    float4 vc = p.col; // 0..255 scaled to 0..1
    float4 outC = vc;

    if (flags0.x != 0u)
    {
        float u, v;
        if (flags0.y != 0u)
        {
            u = p.stq.x * misc.z;
            v = p.stq.y * misc.z;
        }
        else
        {
            float q = (abs(p.stq.z) < 1e-6) ? 1e-6 : abs(p.stq.z);
            u = (p.stq.x / q) * rtTex.z;
            v = (p.stq.y / q) * rtTex.w;
        }
        float4 t = fetchTex(u, v);
        // PS2 texture modulation: (tex * vert) >> 7 => * (255/128)
        float3 vr = vc.rgb * (255.0 / 128.0);
        float va = vc.a * (255.0 / 128.0);
        uint tfx = flags1.x;
        bool tcc = (flags1.y != 0u);
        if (tfx == 0u) // MODULATE
        {
            outC.rgb = saturate(t.rgb * vr);
            outC.a = tcc ? saturate(t.a * va) : vc.a;
        }
        else if (tfx == 1u) // DECAL
        {
            outC.rgb = t.rgb;
            outC.a = tcc ? t.a : vc.a;
        }
        else if (tfx == 2u) // HIGHLIGHT
        {
            outC.rgb = saturate(t.rgb * vr + vc.a);
            outC.a = tcc ? saturate(t.a + vc.a) : vc.a;
        }
        else // HIGHLIGHT2
        {
            outC.rgb = saturate(t.rgb * vr + vc.a);
            outC.a = tcc ? t.a : vc.a;
        }
    }

    if (testReg.x != 0u && testReg.w != 2u)
    {
        uint aByte = (uint)clamp(round(outC.a * 255.0), 0.0, 255.0);
        uint atst = testReg.y;
        uint aref = testReg.z;
        bool aPass = true;
        if (atst == 0u) aPass = false;
        else if (atst == 2u) aPass = (aByte < aref);
        else if (atst == 3u) aPass = (aByte <= aref);
        else if (atst == 4u) aPass = (aByte == aref);
        else if (atst == 5u) aPass = (aByte >= aref);
        else if (atst == 6u) aPass = (aByte > aref);
        else if (atst == 7u) aPass = (aByte != aref);
        if (testReg.w == 0u ? !aPass : aPass) discard;
    }

    if (flags0.z != 0u)
    {
        outC.rgb = lerp(fogCol.rgb, outC.rgb, saturate(p.fog));
    }

    // Scale PS2 alpha (0x80 = 1.0) for D3D11 hardware blending.
    outC.a = saturate(outC.a * (255.0 / 128.0));
    return outC;
}
)";

    uint64_t hashCombine(uint64_t h, uint64_t v)
    {
        return h ^ (v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
    }

    uint64_t makeTexKey(uint32_t tbp0, uint8_t tbw, uint8_t tpsm, uint16_t tw, uint16_t th, uint32_t cbp, uint8_t cpsm, uint8_t csa)
    {
        uint64_t h = 14695981039346656037ull;
        h = hashCombine(h, tbp0);
        h = hashCombine(h, tbw);
        h = hashCombine(h, tpsm);
        h = hashCombine(h, (uint64_t(tw) << 16) | th);
        if (isIndexedPsm(tpsm))
        {
            h = hashCombine(h, cbp);
            h = hashCombine(h, cpsm);
            h = hashCombine(h, csa);
        }
        return h;
    }

    template <typename T>
    void safeRelease(T *&ptr)
    {
        if (ptr)
        {
            ptr->Release();
            ptr = nullptr;
        }
    }
} // namespace

bool GSD3D11Backend::DrawKey::operator==(const DrawKey &o) const
{
    return std::memcmp(this, &o, sizeof(DrawKey)) == 0;
}

GSD3D11Backend::GSD3D11Backend()
{
    static std::once_flag s_initOnce;
    std::call_once(s_initOnce, []() { GSMem::InitLookupTables(); });
    m_pageGen.fill(1ull);
    m_ready = InitD3D11();
}

GSD3D11Backend::~GSD3D11Backend()
{
    StopAsync();
    ShutdownD3D11();
}

bool GSD3D11Backend::InitD3D11()
{
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   levels, 3, D3D11_SDK_VERSION,
                                   &m_device, &chosen, &m_ctx);
    if (FAILED(hr) || !m_device || !m_ctx)
    {
        std::cerr << "[GS-D3D11] D3D11CreateDevice failed (hr=0x" << std::hex << hr << std::dec << "), falling back to CPU.\n";
        return false;
    }

    ID3DBlob *vsBlob = nullptr;
    ID3DBlob *psBlob = nullptr;
    ID3DBlob *errBlob = nullptr;
    hr = D3DCompile(kVSCode, std::strlen(kVSCode), "gs_vs", nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsBlob, &errBlob);
    if (FAILED(hr))
    {
        if (errBlob)
            std::cerr << "[GS-D3D11] VS compile error: " << static_cast<const char *>(errBlob->GetBufferPointer()) << "\n";
        safeRelease(errBlob);
        ShutdownD3D11();
        return false;
    }
    safeRelease(errBlob);

    hr = D3DCompile(kPSCode, std::strlen(kPSCode), "gs_ps", nullptr, nullptr, "main", "ps_4_0", 0, 0, &psBlob, &errBlob);
    if (FAILED(hr))
    {
        if (errBlob)
            std::cerr << "[GS-D3D11] PS compile error: " << static_cast<const char *>(errBlob->GetBufferPointer()) << "\n";
        safeRelease(errBlob);
        safeRelease(vsBlob);
        ShutdownD3D11();
        return false;
    }
    safeRelease(errBlob);

    hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    if (SUCCEEDED(hr))
        hr = m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);

    const D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(GpuVertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(GpuVertex, r), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(GpuVertex, s), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, offsetof(GpuVertex, fog), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (SUCCEEDED(hr))
        hr = m_device->CreateInputLayout(layoutDesc, 4, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);

    safeRelease(vsBlob);
    safeRelease(psBlob);
    if (FAILED(hr))
    {
        ShutdownD3D11();
        return false;
    }

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = static_cast<UINT>(kMaxBatchVerts * sizeof(GpuVertex));
    vbDesc.Usage = D3D11_USAGE_DYNAMIC;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_device->CreateBuffer(&vbDesc, nullptr, &m_vb);
    if (FAILED(hr))
    {
        ShutdownD3D11();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(DrawConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_device->CreateBuffer(&cbDesc, nullptr, &m_cb);
    if (FAILED(hr))
    {
        ShutdownD3D11();
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.ScissorEnable = TRUE;
    rsDesc.DepthClipEnable = FALSE;
    hr = m_device->CreateRasterizerState(&rsDesc, &m_rs);
    if (FAILED(hr))
    {
        ShutdownD3D11();
        return false;
    }

    std::cerr << "[GS-D3D11] Initialized hardware D3D11 backend (feature level 0x"
              << std::hex << chosen << std::dec << ").\n";
#if !defined(AB_RELEASE_NO_DEV_CONSOLE)
    g_activeD3D11Backend.store(this, std::memory_order_release);
#endif
    return true;
}

void GSD3D11Backend::ShutdownD3D11()
{
#if !defined(AB_RELEASE_NO_DEV_CONSOLE)
    GSD3D11Backend *expected = this;
    g_activeD3D11Backend.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#endif
    for (auto &kv : m_rts)
    {
        safeRelease(kv.second.copySrv);
        safeRelease(kv.second.copyTex);
        safeRelease(kv.second.srv);
        safeRelease(kv.second.rtv);
        safeRelease(kv.second.tex);
    }
    m_rts.clear();
    for (auto &kv : m_depths)
    {
        safeRelease(kv.second.dsv);
        safeRelease(kv.second.tex);
    }
    m_depths.clear();
    for (auto &kv : m_texCache)
    {
        safeRelease(kv.second.srv);
        safeRelease(kv.second.tex);
    }
    m_texCache.clear();
    {
        auto &fs = fastStates()[this];
        for (auto &kv : fs.l2Tex)
        {
            safeRelease(kv.second.srv);
            safeRelease(kv.second.tex);
        }
        fs.l2Tex.clear();
        fs.l1Tex.clear();
        fs.vbCursor = 0;
        fs.pipelineBound = false;
        fs.hasLastCb = false;
        fastStates().erase(this);
    }
    for (auto &kv : m_blendCache)
        safeRelease(kv.second);
    m_blendCache.clear();
    for (auto &kv : m_depthStateCache)
        safeRelease(kv.second);
    m_depthStateCache.clear();
    safeRelease(m_staging);
    safeRelease(m_samplerLinear);
    safeRelease(m_samplerPoint);
    safeRelease(m_rs);
    safeRelease(m_cb);
    safeRelease(m_vb);
    safeRelease(m_layout);
    safeRelease(m_ps);
    safeRelease(m_vs);
    safeRelease(m_ctx);
    safeRelease(m_device);
    m_ready = false;
}

void GSD3D11Backend::SetAsync(bool enabled)
{
    if (enabled == m_async)
        return;
    if (enabled)
        StartAsync();
    else
        StopAsync();
}

void GSD3D11Backend::StartAsync()
{
    if (m_async)
        return;
    m_stop.store(false, std::memory_order_release);
    m_async = true;
    m_thread = std::thread([this]() { RunQueue(); });
}

void GSD3D11Backend::StopAsync()
{
    if (!m_async)
        return;
    {
        std::lock_guard<std::mutex> lock(m_qMutex);
        m_stop.store(true, std::memory_order_release);
    }
    m_qReady.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    m_async = false;
}

void GSD3D11Backend::FlushPendingSubmits()
{
    std::vector<GSPrimitiveBatch> toSend;
    {
        std::lock_guard<std::mutex> lock(m_submitMutex);
        if (m_pendingSubmits.empty())
            return;
        toSend.swap(m_pendingSubmits);
        m_pendingSubmits.reserve(kSubmitBatchSize);
    }
    Command c;
    c.kind = Command::Kind::SubmitBatch;
    c.batches = std::move(toSend);
    Enqueue(std::move(c));
}

void GSD3D11Backend::Enqueue(Command &&cmd)
{
    if (cmd.kind != Command::Kind::SubmitBatch)
    {
        FlushPendingSubmits();
    }
    if (!m_async)
    {
        Execute(cmd);
        return;
    }
    bool shouldNotify = false;
    {
        std::unique_lock<std::mutex> lock(m_qMutex);
        if (m_queue.size() >= 65536u)
        {
            m_qReady.notify_one();
            m_qIdle.wait(lock, [this]() { return m_queue.size() < 49152u || m_stop.load(std::memory_order_relaxed); });
        }
        shouldNotify = m_queue.empty();
        // Inject a non-blocking capture whenever vsyncTick advances (matching GSCpuBackend).
        if (m_displayRegs)
        {
            const uint64_t tick = m_displayRegs->vsyncTick.load(std::memory_order_acquire);
            if (tick != m_lastQueuedVSync)
            {
                m_lastQueuedVSync = tick;
                Command cap;
                cap.kind = Command::Kind::Present;
                cap.presentReq.pmode = m_displayRegs->pmode;
                cap.presentReq.smode2 = m_displayRegs->smode2;
                cap.presentReq.dispfb1 = m_displayRegs->dispfb1;
                cap.presentReq.display1 = m_displayRegs->display1;
                cap.presentReq.dispfb2 = m_displayRegs->dispfb2;
                cap.presentReq.display2 = m_displayRegs->display2;
                cap.presentReq.bgcolor = m_displayRegs->bgcolor;
                cap.presentReq.vsyncTick = tick;
                m_queue.push_back(std::move(cap));
            }
        }
        m_queue.push_back(std::move(cmd));
    }
    if (shouldNotify)
        m_qReady.notify_one();
}

void GSD3D11Backend::WaitQueue()
{
    if (!m_async)
        return;
    std::unique_lock<std::mutex> lock(m_qMutex);
    m_qIdle.wait(lock, [this]() { return m_queue.empty() && !m_executing; });
}

void GSD3D11Backend::RunQueue()
{
    std::deque<Command> work;
    for (;;)
    {
        work.clear();
        {
            std::unique_lock<std::mutex> lock(m_qMutex);
            m_qReady.wait(lock, [this]() {
                return m_stop.load(std::memory_order_relaxed) || !m_queue.empty();
            });
            if (m_stop.load(std::memory_order_relaxed) && m_queue.empty())
                return;
            work.swap(m_queue);
            m_executing = true;
        }
        m_qIdle.notify_all();
        for (Command &cmd : work)
            Execute(cmd);
        {
            std::lock_guard<std::mutex> lock(m_qMutex);
            m_executing = false;
            if (m_queue.empty())
                m_qIdle.notify_all();
        }
    }
}

void GSD3D11Backend::Execute(Command &cmd)
{
    m_lastCmdKind.store(static_cast<int>(cmd.kind), std::memory_order_relaxed);
    switch (cmd.kind)
    {
    case Command::Kind::Submit:
        SubmitNow(cmd.batch);
        break;
    case Command::Kind::SubmitBatch:
        for (const GSPrimitiveBatch &b : cmd.batches)
            SubmitNow(b);
        break;
    case Command::Kind::LoadClut:
        LoadClutNow(cmd.tex0, cmd.texclut);
        break;
    case Command::Kind::BeginTransfer:
        BeginTransferNow(cmd.transfer);
        break;
    case Command::Kind::UploadImage:
        UploadImageNow(cmd.data.data(), static_cast<uint32_t>(cmd.data.size()));
        break;
    case Command::Kind::Flush:
        FlushBatch();
        break;
    case Command::Kind::TextureFlush:
        FlushBatch();
#if !defined(AB_RELEASE_NO_DEV_CONSOLE)
        if (g_d3d11ForceVramReload.exchange(false, std::memory_order_acq_rel))
        {
            for (uint32_t p = 0u; p < kPageCount; ++p)
                ++m_pageGen[p];
            ++m_clutGen;
            for (auto &kv : m_rts)
                kv.second.writtenByGpu = false;
            auto &fs = fastStates()[this];
            for (auto &kv : fs.l2Tex)
            {
                safeRelease(kv.second.srv);
                safeRelease(kv.second.tex);
            }
            fs.l2Tex.clear();
            fs.l1Tex.clear();
            fs.hasLastCb = false;
            fs.lastRtv = nullptr;
            fs.lastDsv = nullptr;
            fs.lastBlend = nullptr;
            fs.lastDepth = nullptr;
        }
#endif
        break;
    case Command::Kind::Clear:
        ClearNow(cmd.context, cmd.rgba);
        break;
    case Command::Kind::Present:
    {
        FlushBatch();
        PresentationFrame frame = PresentNow(cmd.presentReq);
        if (frame)
        {
            std::lock_guard<std::mutex> pl(m_presentMutex);
            m_lastFrame = std::move(frame);
        }
        break;
    }
    case Command::Kind::Reset:
        FlushBatch();
        break;
    default:
        break;
    }
}

void GSD3D11Backend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    m_vram = vram;
    m_vramSize = vramSize;
    m_pageGen.fill(1ull);
    std::memset(m_clut, 0, sizeof(m_clut));
}

void GSD3D11Backend::Reset()
{
    Command c;
    c.kind = Command::Kind::Reset;
    Enqueue(std::move(c));
    WaitQueue();
}

void GSD3D11Backend::Submit(const GSPrimitiveBatch &batch)
{
    if (!m_async)
    {
        SubmitNow(batch);
        return;
    }
    bool shouldFlush = false;
    {
        std::lock_guard<std::mutex> lock(m_submitMutex);
        m_pendingSubmits.push_back(batch);
        shouldFlush = (m_pendingSubmits.size() >= kSubmitBatchSize);
    }
    if (shouldFlush)
    {
        FlushPendingSubmits();
    }
}

void GSD3D11Backend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    Command c;
    c.kind = Command::Kind::LoadClut;
    c.tex0 = tex0;
    c.texclut = texclut;
    Enqueue(std::move(c));
}

void GSD3D11Backend::BeginTransfer(const GSTransferCommand &command)
{
    Command c;
    c.kind = Command::Kind::BeginTransfer;
    c.transfer = command;
    Enqueue(std::move(c));
}

void GSD3D11Backend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes == 0u)
        return;
    Command c;
    c.kind = Command::Kind::UploadImage;
    c.data.assign(data, data + sizeBytes);
    Enqueue(std::move(c));
}

void GSD3D11Backend::Flush()
{
    Command c;
    c.kind = Command::Kind::Flush;
    Enqueue(std::move(c));
}

void GSD3D11Backend::TextureFlush()
{
    Command c;
    c.kind = Command::Kind::TextureFlush;
    Enqueue(std::move(c));
}

void GSD3D11Backend::Sync(GSSyncReason reason)
{
    if (reason == GSSyncReason::Presentation)
    {
        return;
    }
    FlushPendingSubmits();
    Flush();
    if (reason == GSSyncReason::Reset || reason == GSSyncReason::DebugReadback)
    {
        WaitQueue();
    }
}

bool GSD3D11Backend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    Command c;
    c.kind = Command::Kind::Clear;
    c.context = context;
    c.rgba = rgba;
    Enqueue(std::move(c));
    return true;
}

uint32_t GSD3D11Backend::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!dst || maxBytes == 0u || m_localToHostBuffer.empty())
        return 0u;
    const uint32_t n = std::min<uint32_t>(maxBytes, static_cast<uint32_t>(m_localToHostBuffer.size()));
    std::memcpy(dst, m_localToHostBuffer.data(), n);
    m_localToHostBuffer.erase(m_localToHostBuffer.begin(), m_localToHostBuffer.begin() + n);
    m_transferState.localToHostPendingBytes = m_localToHostBuffer.size();
    return n;
}

uint32_t GSD3D11Backend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!m_vram)
        return 0u;
    return readVramPsm(psm, m_vram, base, std::max<uint32_t>(bw, 1u), x, y);
}

void GSD3D11Backend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!m_vram)
        return;
    writeVramPsm(psm, m_vram, base, std::max<uint32_t>(bw, 1u), x, y, value);
    const uint32_t bpp = bytesPerPixelApprox(psm);
    const uint32_t byteOff = ((base * 256u) + (y * std::max<uint32_t>(bw, 1u) * 64u + x) * bpp) & (m_vramSize - 1u);
    BumpPageGen(byteOff, bpp);
}

void GSD3D11Backend::SnapshotVram(std::vector<uint8_t> &out) const
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!m_vram || m_vramSize == 0u)
    {
        out.clear();
        return;
    }
    out.assign(m_vram, m_vram + m_vramSize);
}

GSTransferSnapshot GSD3D11Backend::GetTransferSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    return m_transferState;
}

void GSD3D11Backend::BumpPageGen(uint32_t startByte, uint32_t byteCount)
{
    const uint32_t p0 = (startByte / kPageSize) % kPageCount;
    const uint32_t p1 = ((startByte + std::max<uint32_t>(byteCount, 1u) - 1u) / kPageSize) % kPageCount;
    if (p0 <= p1)
    {
        for (uint32_t p = p0; p <= p1; ++p)
            ++m_pageGen[p];
    }
    else
    {
        for (uint32_t p = p0; p < kPageCount; ++p)
            ++m_pageGen[p];
        for (uint32_t p = 0; p <= p1; ++p)
            ++m_pageGen[p];
    }
}

uint64_t GSD3D11Backend::SpanPageGen(uint32_t tbp0, uint32_t tbw, uint32_t psm, uint32_t w, uint32_t h) const
{
    const uint32_t baseByte = tbp0 * 256u;
    uint32_t bytes = 0u;
    const uint32_t stride = std::max<uint32_t>(tbw, 1u) * 64u;
    if (psm == GS_PSM_CT32 || psm == GS_PSM_CT24 || psm == GS_PSM_Z32 || psm == GS_PSM_Z24 || psm == GS_PSM_T8H || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH)
        bytes = stride * std::max<uint32_t>(h, 1u) * 4u;
    else if (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S)
        bytes = stride * std::max<uint32_t>(h, 1u) * 2u;
    else if (psm == GS_PSM_T8)
        bytes = stride * std::max<uint32_t>(h, 1u);
    else
        bytes = (stride * std::max<uint32_t>(h, 1u)) / 2u + 8192u;
    bytes = std::min<uint32_t>(bytes, m_vramSize ? m_vramSize : 4194304u);
    const uint32_t startPage = (baseByte / kPageSize) % kPageCount;
    const uint32_t count = std::min<uint32_t>((bytes + kPageSize - 1u) / kPageSize + 1u, kPageCount);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; ++i)
        sum = hashCombine(sum, m_pageGen[(startPage + i) % kPageCount]);
    (void)w;
    return sum;
}

void GSD3D11Backend::LoadClutNow(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    if (m_hasBatch && m_batchKey.tme && isIndexedPsm(m_batchKey.tpsm))
        FlushBatch();
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!m_vram || tex0.cld == 0u || tex0.cld == 6u || tex0.cld == 7u)
        return;
    const bool fourBit = (tex0.psm == GS_PSM_T4 || tex0.psm == GS_PSM_T4HL || tex0.psm == GS_PSM_T4HH);
    const bool eightBit = (tex0.psm == GS_PSM_T8 || tex0.psm == GS_PSM_T8H);
    if (!fourBit && !eightBit)
        return;
    const bool sixteenBit = (tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S);
    const bool thirtyTwoBit = (tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24);
    if (!sixteenBit && !thirtyTwoBit)
        return;
    const uint32_t count = fourBit ? 16u : 256u;
    const uint32_t cbp = tex0.cbp;
    const uint32_t cpsm = tex0.cpsm;
    const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
    const uint32_t destBase = (static_cast<uint32_t>(tex0.csa) & csaMask) << 4u;
    const bool loadCsm1Suffix = (tex0.csm == 0u && thirtyTwoBit && !fourBit);
    const uint32_t firstEntry = loadCsm1Suffix ? destBase : 0u;
    for (uint32_t entry = firstEntry; entry < count; ++entry)
    {
        uint32_t sx = 0u, sy = 0u, sw = 1u;
        if (tex0.csm == 0u)
        {
            const uint32_t srcIdx = swizzleClutIndexCSM1(entry);
            sx = srcIdx & 0x0Fu;
            sy = srcIdx >> 4u;
        }
        else
        {
            sw = (texclut.cbw != 0u) ? static_cast<uint32_t>(texclut.cbw) : 1u;
            sx = (static_cast<uint32_t>(texclut.cou) << 4u) + entry;
            sy = static_cast<uint32_t>(texclut.cov);
        }
        uint32_t px = readVramPsm(cpsm, m_vram, cbp, sw, sx, sy);
        if (cpsm == GS_PSM_CT24)
            px |= 0x80000000u;
        else if (sixteenBit)
            px = rgba5551ToRgba8888(px);
        const uint32_t dstIdx = (loadCsm1Suffix ? entry : (destBase + entry)) & 0xFFu;
        std::memcpy(m_clut + dstIdx * 4u, &px, 4u);
    }
    ++m_clutGen;
}

void GSD3D11Backend::BeginTransferNow(const GSTransferCommand &cmd)
{
    std::lock_guard<std::mutex> lock(m_vramMutex);
    m_transfer = cmd;
    m_transferState.x = cmd.trxpos.dsax;
    m_transferState.y = cmd.trxpos.dsay;
    m_transferState.totalPixels = static_cast<uint32_t>(cmd.trxreg.rrw) * static_cast<uint32_t>(cmd.trxreg.rrh);
    m_transferState.copiedPixels = 0u;
    m_transferState.direction = cmd.direction;
    m_transferState.localToHostPendingBytes = 0u;
    m_uploadCarry.clear();
}

void GSD3D11Backend::UploadImageNow(const uint8_t *data, uint32_t sizeBytes)
{
    if (m_hasBatch && m_batchKey.tme)
    {
        const uint32_t dbpByte = m_transfer.bitbltbuf.dbp * 256u;
        const uint32_t tbpByte = m_batchKey.tbp0 * 256u;
        if (dbpByte == tbpByte || (dbpByte >= tbpByte && dbpByte < tbpByte + 262144u))
            FlushBatch();
    }
    std::lock_guard<std::mutex> lock(m_vramMutex);
    if (!data || sizeBytes == 0u || !m_vram || m_transferState.direction != 0u)
        return;
    const uint32_t dbp = m_transfer.bitbltbuf.dbp;
    const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
    const uint32_t dpsm = m_transfer.bitbltbuf.dpsm;
    const uint32_t dsax = m_transfer.trxpos.dsax;
    const uint32_t rrw = m_transfer.trxreg.rrw;
    if (rrw == 0u || m_transfer.trxreg.rrh == 0u || m_transferState.totalPixels == 0u)
        return;

    const uint8_t *src = data;
    uint32_t rem = sizeBytes;
    if (!m_uploadCarry.empty())
    {
        m_uploadCarry.insert(m_uploadCarry.end(), data, data + sizeBytes);
        src = m_uploadCarry.data();
        rem = static_cast<uint32_t>(m_uploadCarry.size());
    }

    uint32_t bpp = 4u;
    if (dpsm == GS_PSM_CT24 || dpsm == GS_PSM_Z24)
        bpp = 3u;
    else if (dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S || dpsm == GS_PSM_Z16 || dpsm == GS_PSM_Z16S)
        bpp = 2u;
    else if (dpsm == GS_PSM_T8 || dpsm == GS_PSM_T8H)
        bpp = 1u;
    else if (dpsm == GS_PSM_T4 || dpsm == GS_PSM_T4HL || dpsm == GS_PSM_T4HH)
        bpp = 0u; // nibble

    const uint32_t endX = dsax + rrw;
    auto writeFn = [&](uint32_t x, uint32_t y, uint32_t v)
    {
        writeVramPsm(dpsm, m_vram, dbp, dbw, x, y, v);
    };
    uint32_t pos = 0;
    if (dpsm == GS_PSM_CT32)
    {
        while (pos + 4u <= rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            uint32_t v;
            std::memcpy(&v, src + pos, 4u);
            pos += 4u;
            GSMem::WriteCT32(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, v);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else if (dpsm == GS_PSM_T8)
    {
        while (pos < rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            GSMem::WriteP8(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, src[pos++]);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else if (dpsm == GS_PSM_T4)
    {
        while (pos < rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            const uint8_t byte = src[pos++];
            GSMem::WriteP4(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, byte & 0xFu);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
            if (m_transferState.copiedPixels < m_transferState.totalPixels)
            {
                GSMem::WriteP4(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, (byte >> 4) & 0xFu);
                ++m_transferState.copiedPixels;
                if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
            }
        }
    }
    else if (bpp == 4u)
    {
        while (pos + 4u <= rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            uint32_t v;
            std::memcpy(&v, src + pos, 4u);
            pos += 4u;
            writeFn(m_transferState.x, m_transferState.y, v);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else if (bpp == 3u)
    {
        while (pos + 3u <= rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            const uint32_t v = src[pos] | (static_cast<uint32_t>(src[pos + 1]) << 8) | (static_cast<uint32_t>(src[pos + 2]) << 16);
            pos += 3u;
            writeFn(m_transferState.x, m_transferState.y, v);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else if (bpp == 2u)
    {
        while (pos + 2u <= rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            uint16_t v;
            std::memcpy(&v, src + pos, 2u);
            pos += 2u;
            writeFn(m_transferState.x, m_transferState.y, v);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else if (bpp == 1u)
    {
        while (pos < rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            writeFn(m_transferState.x, m_transferState.y, src[pos++]);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
        }
    }
    else
    {
        while (pos < rem && m_transferState.copiedPixels < m_transferState.totalPixels)
        {
            const uint8_t byte = src[pos++];
            writeFn(m_transferState.x, m_transferState.y, byte & 0xFu);
            ++m_transferState.copiedPixels;
            if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
            if (m_transferState.copiedPixels < m_transferState.totalPixels)
            {
                writeFn(m_transferState.x, m_transferState.y, (byte >> 4) & 0xFu);
                ++m_transferState.copiedPixels;
                if (++m_transferState.x >= endX) { m_transferState.x = dsax; ++m_transferState.y; }
            }
        }
    }

    if (pos < rem && m_transferState.copiedPixels < m_transferState.totalPixels)
    {
        std::vector<uint8_t> tail(src + pos, src + rem);
        m_uploadCarry.swap(tail);
    }
    else
    {
        m_uploadCarry.clear();
    }

    // Bump dirty generations only for the exact destination VRAM span touched by this transfer.
    const uint32_t effNum = (bpp == 0u) ? 1u : bpp;
    const uint32_t effDen = (bpp == 0u) ? 2u : 1u;
    const uint32_t rowBytes = (dbw * 64u * effNum) / effDen;
    const uint32_t vramMask = m_vramSize ? (m_vramSize - 1u) : 0x3FFFFFu;
    const uint32_t baseByte = (dbp * 256u) & vramMask;
    const uint32_t maxBytes = m_vramSize ? m_vramSize : 4194304u;
    const uint32_t spanBytes = std::min<uint32_t>(
        std::max<uint32_t>((m_transfer.trxpos.dsay + m_transfer.trxreg.rrh) * rowBytes, sizeBytes),
        maxBytes);
    BumpPageGen(baseByte, spanBytes);

    // If a CPU UploadImage overwrites an existing RT's memory, prefer decoding from VRAM until GPU draws to it again.
    const uint32_t endByte = baseByte + spanBytes;
    for (auto &kv : m_rts)
    {
        const uint32_t rtBase = GSInternal::framePageBaseToBlock(kv.first) * 256u;
        if (rtBase >= baseByte && rtBase < endByte)
            kv.second.writtenByGpu = false;
    }
}

GSD3D11Backend::RenderTarget *GSD3D11Backend::GetOrCreateRT(uint32_t fbp, uint32_t width, uint32_t height)
{
    const uint32_t w = std::max<uint32_t>(width, kDefaultRtW);
    const uint32_t h = std::max<uint32_t>(height, kDefaultRtH);
    auto it = m_rts.find(fbp);
    if (it != m_rts.end() && it->second.width == w && it->second.height == h)
        return &it->second;
    if (it != m_rts.end())
    {
        safeRelease(it->second.copySrv);
        safeRelease(it->second.copyTex);
        safeRelease(it->second.srv);
        safeRelease(it->second.rtv);
        safeRelease(it->second.tex);
        m_rts.erase(it);
        auto &fs = fastStates()[this];
        fs.lastRtv = nullptr;
        fs.lastVpW = 0;
        fs.lastVpH = 0;
        fs.lastScR = -1;
    }
    RenderTarget rt{};
    rt.width = w;
    rt.height = h;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &rt.tex)))
        return nullptr;
    if (FAILED(m_device->CreateRenderTargetView(rt.tex, nullptr, &rt.rtv)))
    {
        safeRelease(rt.tex);
        return nullptr;
    }
    m_device->CreateShaderResourceView(rt.tex, nullptr, &rt.srv);
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(m_device->CreateTexture2D(&td, nullptr, &rt.copyTex)))
        m_device->CreateShaderResourceView(rt.copyTex, nullptr, &rt.copySrv);
    const float clearCol[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_ctx->ClearRenderTargetView(rt.rtv, clearCol);
    auto res = m_rts.emplace(fbp, rt);
    return &res.first->second;
}

GSD3D11Backend::DepthTarget *GSD3D11Backend::GetOrCreateDepth(uint32_t zbp, uint32_t width, uint32_t height)
{
    const uint32_t w = std::max<uint32_t>(width, kDefaultRtW);
    const uint32_t h = std::max<uint32_t>(height, kDefaultRtH);
    auto it = m_depths.find(zbp);
    if (it != m_depths.end() && it->second.width == w && it->second.height == h)
        return &it->second;
    if (it != m_depths.end())
    {
        safeRelease(it->second.dsv);
        safeRelease(it->second.tex);
        m_depths.erase(it);
        fastStates()[this].lastDsv = nullptr;
    }
    DepthTarget dt{};
    dt.width = w;
    dt.height = h;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &dt.tex)))
        return nullptr;
    if (FAILED(m_device->CreateDepthStencilView(dt.tex, nullptr, &dt.dsv)))
    {
        safeRelease(dt.tex);
        return nullptr;
    }
    m_ctx->ClearDepthStencilView(dt.dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
    auto res = m_depths.emplace(zbp, dt);
    return &res.first->second;
}

ID3D11ShaderResourceView *GSD3D11Backend::GetOrUploadTexture(const DrawKey &key)
{
    if (!key.tme)
        return nullptr;
    // Self-alias: sampling the active framebuffer (e.g., Altered Beast trifan distortion/glow).
    if (key.tbp0 == GSInternal::framePageBaseToBlock(key.fbp))
    {
        auto it = m_rts.find(key.fbp);
        RenderTarget *rt = (it != m_rts.end()) ? &it->second : nullptr;
        if (!rt)
        {
            extern int ps2xGetGraphicsInternalScale();
            const uint32_t resScale = static_cast<uint32_t>(std::clamp(ps2xGetGraphicsInternalScale(), 1, 4));
            rt = GetOrCreateRT(key.fbp, kDefaultRtW * resScale, kDefaultRtH * resScale);
        }
        if (rt && rt->copyTex && rt->copySrv)
        {
            m_ctx->CopyResource(rt->copyTex, rt->tex);
            return rt->copySrv;
        }
        return nullptr;
    }
    // Check if sampling another existing RT that was actually rendered by the GPU (not overwritten by UploadImage).
    for (const auto &kv : m_rts)
    {
        if (kv.second.writtenByGpu && key.tbp0 == GSInternal::framePageBaseToBlock(kv.first) && kv.second.srv)
            return kv.second.srv;
    }

    uint64_t clutHash = 0ull;
    if (isIndexedPsm(key.tpsm))
    {
        if (m_cachedClutGen != m_clutGen)
        {
            for (uint32_t slot = 0; slot < 16u; ++slot)
            {
                const uint32_t base = (slot * 16u) & 0xFFu;
                uint64_t h16 = 14695981039346656037ull;
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    uint32_t px = 0;
                    std::memcpy(&px, m_clut + ((base + i) & 0xFFu) * 4u, 4u);
                    h16 = (h16 ^ px) * 1099511628211ull;
                }
                m_cachedClutHash16[slot] = h16;

                uint64_t h256 = h16;
                for (uint32_t i = 16u; i < 256u; ++i)
                {
                    uint32_t px = 0;
                    std::memcpy(&px, m_clut + ((base + i) & 0xFFu) * 4u, 4u);
                    h256 = (h256 ^ px) * 1099511628211ull;
                }
                m_cachedClutHash256[slot] = h256;
            }
            m_cachedClutGen = m_clutGen;
        }
        const bool fourBit = (key.tpsm == GS_PSM_T4 || key.tpsm == GS_PSM_T4HL || key.tpsm == GS_PSM_T4HH);
        const uint32_t slot = key.csa & 0xFu;
        clutHash = fourBit ? m_cachedClutHash16[slot] : m_cachedClutHash256[slot];
    }
    const uint64_t tkey = hashCombine(makeTexKey(key.tbp0, key.tbw, key.tpsm, key.tw, key.th, key.cbp, key.cpsm, key.csa), clutHash);
    const uint64_t vGen = SpanPageGen(key.tbp0, key.tbw, key.tpsm, key.tw, key.th);
    const uint32_t w = std::max<uint32_t>(key.tw, 1u);
    const uint32_t h = std::max<uint32_t>(key.th, 1u);

    // Durante o vídeo em loop do menu principal (MV_ADV_TITLE_LP*), suprime as faixas SD do
    // vídeo de fundo (retornando preto puro 1x1) para que o vídeo HD seja composto perfeitamente
    // atrás dos botões do menu ("Press START", "New Game", "Load Game", "Options").
    if ((key.tpsm == GS_PSM_CT32 || key.tpsm == GS_PSM_CT24) && w >= 128u && h >= 128u && ps2xHdTitleLoopIsActive())
    {
        static ID3D11Texture2D *s_blankTex = nullptr;
        static ID3D11ShaderResourceView *s_blankSrv = nullptr;
        if (!s_blankTex)
        {
            const uint32_t zeroPx = 0x00000000u;
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 1;
            td.Height = 1;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = &zeroPx;
            init.SysMemPitch = 4u;
            if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &s_blankTex)))
            {
                m_device->CreateShaderResourceView(s_blankTex, nullptr, &s_blankSrv);
            }
        }
        if (s_blankSrv)
        {
            return s_blankSrv;
        }
    }
    const uint64_t kbGen = ((w == 256u && h == 512u) || (w == 128u && h == 128u))
                               ? gs_kb_icons::g_kbGen.load(std::memory_order_acquire)
                               : 0ull;
    const uint64_t hdGen = gs_hd_tex::currentGen();
    const uint64_t cGen = clutHash ^ (kbGen * 0x9E3779B97F4A7C15ull) ^ (hdGen * 0xBF58476D1CE4E5B9ull);

    const uint64_t hdReadyVer = (hdGen != 0ull) ? gs_hd_tex::readyVersion() : 0ull;

    auto &fs = fastStates()[this];
    if (fs.hdUploadBudgetFrame != m_frameCounter)
    {
        fs.hdUploadBudgetFrame = m_frameCounter;
        fs.hdUploadsThisFrame = 0u;
        fs.hdUploadBytesThisFrame = 0u;
    }

    auto tryPromotePendingInPlace = [&](L2CachedTex &entry) -> ID3D11ShaderResourceView *
    {
        entry.lastUsedFrame = m_frameCounter;
        if (!entry.pendingHd || entry.pendingHdVer == hdReadyVer)
            return entry.srv;

        // Orçamento de upload HD por frame: evita engasgos de PCIe/driver no início do combate
        constexpr uint32_t kMaxHdPromotionsPerFrame = 2u;
        constexpr size_t kMaxHdUploadBytesPerFrame = 8u * 1024u * 1024u;
        if (fs.hdUploadsThisFrame >= kMaxHdPromotionsPerFrame ||
            fs.hdUploadBytesThisFrame >= kMaxHdUploadBytesPerFrame)
        {
            return entry.srv;
        }

        const uint32_t *hdData = nullptr;
        uint32_t hdW = 0, hdH = 0;
        if (!gs_hd_tex::tryConsumeReadyByKey(entry.pendingHdKey, hdData, hdW, hdH))
        {
            // Ainda na fila do worker: marca versão verificada e retorna em O(1) sem re-ler VRAM!
            entry.pendingHdVer = hdReadyVer;
            return entry.srv;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = hdW;
        td.Height = hdH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = hdData;
        init.SysMemPitch = hdW * 4u;
        ID3D11Texture2D *newTex = nullptr;
        ID3D11ShaderResourceView *newSrv = nullptr;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &newTex)) && newTex)
        {
            if (SUCCEEDED(m_device->CreateShaderResourceView(newTex, nullptr, &newSrv)) && newSrv)
            {
                safeRelease(entry.srv);
                safeRelease(entry.tex);
                entry.tex = newTex;
                entry.srv = newSrv;
                entry.pendingHd = false;
                entry.isHd = true;
                entry.pendingHdVer = hdReadyVer;
                ++fs.hdUploadsThisFrame;
                fs.hdUploadBytesThisFrame += static_cast<size_t>(hdW) * hdH * 4u;
                ++m_statTexUploads;
                return entry.srv;
            }
            safeRelease(newTex);
        }
        entry.pendingHdVer = hdReadyVer;
        return entry.srv;
    };

    auto l1It = fs.l1Tex.find(tkey);
    if (l1It != fs.l1Tex.end() && l1It->second.vramGen == vGen && l1It->second.clutGen == cGen)
    {
        auto l2Hit = fs.l2Tex.find(l1It->second.contentKey);
        if (l2Hit != fs.l2Tex.end())
        {
            ID3D11ShaderResourceView *srv = tryPromotePendingInPlace(l2Hit->second);
            l1It->second.srv = srv;
            return srv;
        }
    }

    const uint32_t spanBytes = computeTexSpanBytes(key.tbw, key.tpsm, w, h, m_vramSize);
    uint64_t rawHash = 0ull;
    {
        std::lock_guard<std::mutex> lock(m_vramMutex);
        rawHash = hashVramSpanFast(m_vram, m_vramSize, key.tbp0 * 256u, spanBytes);
    }
    const uint64_t metaKey = (static_cast<uint64_t>(key.tpsm & 0x3Fu) << 44u) |
                             (static_cast<uint64_t>(key.tbp0 & 31u) << 38u) |
                             (static_cast<uint64_t>(key.tbw & 0x3Fu) << 32u) |
                             (static_cast<uint64_t>(w & 0x7FFu) << 16u) |
                             static_cast<uint64_t>(h & 0x7FFu);
    const uint64_t contentKey = hashCombine(rawHash, hashCombine(cGen, metaKey));

    auto l2It = fs.l2Tex.find(contentKey);
    if (l2It != fs.l2Tex.end() && l2It->second.width == w && l2It->second.height == h && l2It->second.srv)
    {
        ID3D11ShaderResourceView *srv = tryPromotePendingInPlace(l2It->second);
        fs.l1Tex[tkey] = L1TexSlot{vGen, cGen, contentKey, srv};
        return srv;
    }

    // Evict stale entries if L2 cache grows large (mantém texturas HD por mais tempo para evitar re-upload em combate).
    if (fs.l2Tex.size() > 2048u)
    {
        for (auto eit = fs.l2Tex.begin(); eit != fs.l2Tex.end();)
        {
            const uint64_t maxAge = eit->second.isHd ? 900u : 300u;
            if (m_frameCounter - eit->second.lastUsedFrame > maxAge)
            {
                safeRelease(eit->second.srv);
                safeRelease(eit->second.tex);
                eit = fs.l2Tex.erase(eit);
            }
            else
                ++eit;
        }
        if (fs.l1Tex.size() > 3072u)
            fs.l1Tex.clear();
    }

    const bool indexed = isIndexedPsm(key.tpsm);
    const bool canDirectHdHash = (hdGen != 0ull && kbGen == 0ull && gs_hd_tex::supportsDirectBlockHash(key.tpsm, w, h));
    const uint32_t *uploadData = nullptr;
    uint32_t uploadW = w;
    uint32_t uploadH = h;
    bool pendingHd = false;
    bool isHd = false;
    gs_hd_tex::PairKey pendingHdKey{};

    // Fast-path: se HD já está decodificada em RAM, pula 100% da decodificação CPU pixel-a-pixel da VRAM!
    if (canDirectHdHash)
    {
        uint64_t pcsx2TexHash = 0ull;
        uint64_t pcsx2ClutHash = 0ull;
        uint64_t pcsx2ClutHash16 = 0ull;
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            const uint32_t tbw = std::max<uint32_t>(key.tbw, 1u);
            gs_hd_tex::computePcsx2Hashes(
                m_vram, m_vramSize, m_clut,
                key.tbp0, tbw, key.tpsm, key.csa, w, h,
                nullptr, nullptr,
                pcsx2TexHash, pcsx2ClutHash, pcsx2ClutHash16);
        }
        const uint32_t *hdData = nullptr;
        uint32_t hdW = 0, hdH = 0;
        if (gs_hd_tex::tryGetReplacementPcsx2Async(pcsx2TexHash, pcsx2ClutHash, pcsx2ClutHash16,
                                                   indexed, w, h, hdData, hdW, hdH, pendingHd, pendingHdKey))
        {
            uploadData = hdData;
            uploadW = hdW;
            uploadH = hdH;
            isHd = true;
        }
    }

    static thread_local std::vector<uint32_t> rgba;
    if (!uploadData)
    {
        rgba.resize(static_cast<size_t>(w) * h);
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            const uint32_t tbw = std::max<uint32_t>(key.tbw, 1u);
            if (key.tpsm == GS_PSM_CT32)
            {
                for (uint32_t y = 0; y < h; ++y)
                {
                    uint32_t *row = rgba.data() + y * w;
                    for (uint32_t x = 0; x < w; ++x)
                        row[x] = GSMem::ReadCT32(m_vram, key.tbp0, tbw, x, y);
                }
            }
            else if (key.tpsm == GS_PSM_T8)
            {
                const uint32_t base = key.csa * 16u;
                for (uint32_t y = 0; y < h; ++y)
                {
                    uint32_t *row = rgba.data() + y * w;
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        const uint32_t idx = (base + GSMem::ReadP8(m_vram, key.tbp0, tbw, x, y)) & 0xFFu;
                        std::memcpy(row + x, m_clut + idx * 4u, 4u);
                    }
                }
            }
            else if (key.tpsm == GS_PSM_T4)
            {
                const uint32_t base = key.csa * 16u;
                for (uint32_t y = 0; y < h; ++y)
                {
                    uint32_t *row = rgba.data() + y * w;
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        const uint32_t idx = (base + GSMem::ReadP4(m_vram, key.tbp0, tbw, x, y)) & 0xFFu;
                        std::memcpy(row + x, m_clut + idx * 4u, 4u);
                    }
                }
            }
            else
            {
                auto fetchFn = GSMem::TextureFetcher(key.tpsm);
                GSMem::TexturePageCache dummyCache;
                const bool is16 = (key.tpsm == GS_PSM_CT16 || key.tpsm == GS_PSM_CT16S || key.tpsm == GS_PSM_Z16 || key.tpsm == GS_PSM_Z16S);
                for (uint32_t y = 0; y < h; ++y)
                {
                    uint32_t *row = rgba.data() + y * w;
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        const uint32_t raw = fetchFn(dummyCache, m_vram, key.tbp0, tbw, x, y);
                        if (indexed)
                        {
                            const uint32_t idx = (key.csa * 16u + (raw & 0xFFu)) & 0xFFu;
                            std::memcpy(row + x, m_clut + idx * 4u, 4u);
                        }
                        else if (is16)
                        {
                            row[x] = rgba5551ToRgba8888(raw);
                        }
                        else
                        {
                            row[x] = (key.tpsm == GS_PSM_CT24) ? (raw | 0x80000000u) : raw;
                        }
                    }
                }
            }
        }

        if (kbGen != 0ull)
        {
            gs_kb_icons::patchKeyboardIconsIfMatched(rgba.data(), w, h);
        }

        uploadData = rgba.data();
        if (hdGen != 0ull && !canDirectHdHash)
        {
            uint64_t pcsx2TexHash = 0ull;
            uint64_t pcsx2ClutHash = 0ull;
            uint64_t pcsx2ClutHash16 = 0ull;
            const bool needSmallIdx = indexed && !gs_hd_tex::supportsDirectBlockHash(key.tpsm, w, h);
            static thread_local std::vector<uint8_t> smallIdx;
            {
                std::lock_guard<std::mutex> lock(m_vramMutex);
                const uint32_t tbw = std::max<uint32_t>(key.tbw, 1u);
                if (needSmallIdx)
                {
                    smallIdx.resize(static_cast<size_t>(w) * h);
                    auto fetchFn = GSMem::TextureFetcher(key.tpsm);
                    GSMem::TexturePageCache dummyCache;
                    for (uint32_t y = 0; y < h; ++y)
                    {
                        uint8_t *dst = smallIdx.data() + y * w;
                        for (uint32_t x = 0; x < w; ++x)
                        {
                            dst[x] = static_cast<uint8_t>(fetchFn(dummyCache, m_vram, key.tbp0, tbw, x, y) & 0xFFu);
                        }
                    }
                }
                gs_hd_tex::computePcsx2Hashes(
                    m_vram, m_vramSize, m_clut,
                    key.tbp0, tbw, key.tpsm, key.csa, w, h,
                    rgba.data(), needSmallIdx ? smallIdx.data() : nullptr,
                    pcsx2TexHash, pcsx2ClutHash, pcsx2ClutHash16);
            }
            const uint32_t *hdData = nullptr;
            uint32_t hdW = 0, hdH = 0;
            if (gs_hd_tex::tryGetReplacementPcsx2Async(pcsx2TexHash, pcsx2ClutHash, pcsx2ClutHash16,
                                                       indexed, w, h, hdData, hdW, hdH, pendingHd, pendingHdKey))
            {
                uploadData = hdData;
                uploadW = hdW;
                uploadH = hdH;
                isHd = true;
            }
        }
    }

    L2CachedTex ct{};
    ct.width = w;
    ct.height = h;
    ct.lastUsedFrame = m_frameCounter;
    ct.pendingHd = pendingHd;
    ct.isHd = isHd;
    ct.pendingHdVer = hdReadyVer;
    ct.pendingHdKey = pendingHdKey;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = uploadW;
    td.Height = uploadH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = uploadData;
    init.SysMemPitch = uploadW * 4u;
    if (FAILED(m_device->CreateTexture2D(&td, &init, &ct.tex)))
        return nullptr;
    m_device->CreateShaderResourceView(ct.tex, nullptr, &ct.srv);
    auto res = fs.l2Tex.emplace(contentKey, ct);
    fs.l1Tex[tkey] = L1TexSlot{vGen, cGen, contentKey, res.first->second.srv};
    ++m_statTexUploads;
    return res.first->second.srv;
}

ID3D11BlendState *GSD3D11Backend::GetOrCreateBlend(const DrawKey &key)
{
    const uint64_t bkey = (key.abe ? 1ull : 0ull) | (uint64_t(key.asel) << 1) | (uint64_t(key.bsel) << 3) |
                          (uint64_t(key.csel) << 5) | (uint64_t(key.dsel) << 7) | (uint64_t(key.fbMask) << 9);
    auto it = m_blendCache.find(bkey);
    if (it != m_blendCache.end())
        return it->second;

    D3D11_BLEND_DESC bd{};
    auto &rt = bd.RenderTarget[0];
    rt.RenderTargetWriteMask = key.fbMask;
    if (key.abe)
    {
        rt.BlendEnable = TRUE;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlendAlpha = D3D11_BLEND_ZERO;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;

        // Common PS2 formulas: (A - B) * C + D
        if (key.asel == 0 && key.bsel == 1 && key.dsel == 1) // Cs*C + Cd*(1-C)
        {
            rt.SrcBlend = (key.csel == 2) ? D3D11_BLEND_BLEND_FACTOR : (key.csel == 1 ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_SRC_ALPHA);
            rt.DestBlend = (key.csel == 2) ? D3D11_BLEND_INV_BLEND_FACTOR : (key.csel == 1 ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_SRC_ALPHA);
        }
        else if (key.asel == 0 && key.bsel == 2 && key.dsel == 1) // Cs*C + Cd (additive)
        {
            rt.SrcBlend = (key.csel == 2) ? D3D11_BLEND_BLEND_FACTOR : (key.csel == 1 ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_SRC_ALPHA);
            rt.DestBlend = D3D11_BLEND_ONE;
        }
        else if (key.asel == 1 && key.bsel == 0 && key.dsel == 2) // Cd - Cs (approx)
        {
            rt.BlendOp = D3D11_BLEND_OP_REV_SUBTRACT;
            rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D11_BLEND_ONE;
        }
        else if (key.asel == 0 && key.bsel == 2 && key.dsel == 2) // Cs*C
        {
            rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D11_BLEND_ZERO;
        }
        else
        {
            rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        }
    }
    ID3D11BlendState *bs = nullptr;
    m_device->CreateBlendState(&bd, &bs);
    m_blendCache.emplace(bkey, bs);
    return bs;
}

ID3D11DepthStencilState *GSD3D11Backend::GetOrCreateDepthState(const DrawKey &key)
{
    const uint32_t dkey = (key.ztest & 3u) | (key.zwrite ? 4u : 0u);
    auto it = m_depthStateCache.find(dkey);
    if (it != m_depthStateCache.end())
        return it->second;

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = key.zwrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    switch (key.ztest & 3u)
    {
    case 0:
        dd.DepthFunc = D3D11_COMPARISON_NEVER;
        break;
    case 1:
        dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        break;
    case 2:
        dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        break;
    case 3:
        dd.DepthFunc = D3D11_COMPARISON_GREATER;
        break;
    }
    ID3D11DepthStencilState *ds = nullptr;
    m_device->CreateDepthStencilState(&dd, &ds);
    m_depthStateCache.emplace(dkey, ds);
    return ds;
}

void GSD3D11Backend::SubmitNow(const GSPrimitiveBatch &batch)
{
    if (!m_ready || batch.vertexCount == 0u)
        return;

    const GSDrawState &st = batch.state;
    const auto &ctx = st.context;
    const uint8_t type = st.prim.type;
    if (type != GS_PRIM_TRIANGLE && type != GS_PRIM_TRISTRIP &&
        type != GS_PRIM_TRIFAN && type != GS_PRIM_SPRITE)
        return;

    DrawKey key;
    std::memset(&key, 0, sizeof(key));
    key.fbp = ctx.frame.fbp;
    key.fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
    key.fpsm = ctx.frame.psm;
    key.zbp = ctx.zbuf.zbp;
    key.zpsm = ctx.zbuf.psm;
    key.zwrite = !ctx.zbuf.zmask;
    const bool zte = ((ctx.test >> 16) & 1u) != 0u;
    key.ztest = zte ? static_cast<uint8_t>((ctx.test >> 17) & 3u) : 1u;
    key.abe = st.prim.abe;
    key.asel = static_cast<uint8_t>(ctx.alpha & 3u);
    key.bsel = static_cast<uint8_t>((ctx.alpha >> 2) & 3u);
    key.csel = static_cast<uint8_t>((ctx.alpha >> 4) & 3u);
    key.dsel = static_cast<uint8_t>((ctx.alpha >> 6) & 3u);
    key.fix = static_cast<uint8_t>((ctx.alpha >> 32) & 0xFFu);
    key.pabe = st.pabe;
    uint8_t mask = 0xFu;
    if ((ctx.frame.fbmsk & 0x000000FFu) == 0x000000FFu) mask &= ~1u;
    if ((ctx.frame.fbmsk & 0x0000FF00u) == 0x0000FF00u) mask &= ~2u;
    if ((ctx.frame.fbmsk & 0x00FF0000u) == 0x00FF0000u) mask &= ~4u;
    if ((ctx.frame.fbmsk & 0xFF000000u) == 0xFF000000u || ctx.frame.psm == GS_PSM_CT24) mask &= ~8u;
    key.fbMask = mask;
    key.tme = st.prim.tme;
    key.fst = st.prim.fst;
    key.fge = st.prim.fge;
    key.linear = st.linearFilter;
    key.tfx = ctx.tex0.tfx;
    key.tcc = ctx.tex0.tcc;
    key.tbp0 = ctx.tex0.tbp0;
    key.tbw = std::max<uint8_t>(ctx.tex0.tbw, 1u);
    key.tpsm = ctx.tex0.psm;
    key.tw = std::max<uint16_t>(st.textureWidth, 1u);
    key.th = std::max<uint16_t>(st.textureHeight, 1u);
    key.cbp = ctx.tex0.cbp;
    key.cpsm = ctx.tex0.cpsm;
    key.csm = ctx.tex0.csm;
    key.csa = ctx.tex0.csa;
    key.clamp = ctx.clamp;
    key.test = ctx.test;
    key.fogR = st.fogR;
    key.fogG = st.fogG;
    key.fogB = st.fogB;
    key.scX0 = ctx.scissor.x0;
    key.scY0 = ctx.scissor.y0;
    key.scX1 = ctx.scissor.x1;
    key.scY1 = ctx.scissor.y1;
    key.ofx = ctx.xyoffset.ofx;
    key.ofy = ctx.xyoffset.ofy;

    if (m_hasBatch && (!(key == m_batchKey) || m_batchVerts.size() + 6u > kMaxBatchVerts))
        FlushBatch();

    if (!m_hasBatch)
    {
        m_batchKey = key;
        m_hasBatch = true;
    }

    const float ofx = static_cast<float>(ctx.xyoffset.ofx >> 4);
    const float ofy = static_cast<float>(ctx.xyoffset.ofy >> 4);
    const double zScale = zScaleForPsm(ctx.zbuf.psm);
    auto makeVert = [&](const GSVertex &v, const GSVertex &flatSrc) -> GpuVertex
    {
        const GSVertex &c = st.prim.iip ? v : flatSrc;
        GpuVertex gv{};
        gv.x = v.x - ofx;
        gv.y = v.y - ofy;
        gv.z = static_cast<float>(std::clamp(v.z * zScale, 0.0, 1.0));
        gv.r = c.r / 255.0f;
        gv.g = c.g / 255.0f;
        gv.b = c.b / 255.0f;
        gv.a = c.a / 255.0f;
        if (st.prim.fst)
        {
            gv.s = static_cast<float>(v.u) * (1.0f / 16.0f);
            gv.t = static_cast<float>(v.v) * (1.0f / 16.0f);
            gv.q = 1.0f;
        }
        else
        {
            gv.s = v.s;
            gv.t = v.t;
            gv.q = v.q;
        }
        gv.fog = v.fog / 255.0f;
        return gv;
    };

    if (type == GS_PRIM_SPRITE && batch.vertexCount >= 2u)
    {
        const GSVertex &v0 = batch.vertices[0];
        const GSVertex &v1 = batch.vertices[1];
        GSVertex tl = v0, tr = v1, bl = v0, br = v1;
        tr.x = v1.x; tr.y = v0.y; tr.z = v1.z; tr.u = v1.u; tr.v = v0.v; tr.s = v1.s; tr.t = v0.t; tr.q = v1.q;
        bl.x = v0.x; bl.y = v1.y; bl.z = v1.z; bl.u = v0.u; bl.v = v1.v; bl.s = v0.s; bl.t = v1.t; bl.q = v1.q;
        tl.z = v1.z;
        GpuVertex a = makeVert(tl, v1), b = makeVert(tr, v1), c = makeVert(bl, v1), d = makeVert(br, v1);
        m_batchVerts.push_back(a);
        m_batchVerts.push_back(b);
        m_batchVerts.push_back(c);
        m_batchVerts.push_back(b);
        m_batchVerts.push_back(d);
        m_batchVerts.push_back(c);
        m_statTris += 2;
    }
    else if (batch.vertexCount >= 3u)
    {
        const GSVertex &v0 = batch.vertices[0];
        const GSVertex &v1 = batch.vertices[1];
        const GSVertex &v2 = batch.vertices[2];
        m_batchVerts.push_back(makeVert(v0, v2));
        m_batchVerts.push_back(makeVert(v1, v2));
        m_batchVerts.push_back(makeVert(v2, v2));
        ++m_statTris;
    }
}

void GSD3D11Backend::FlushBatch()
{
    if (!m_hasBatch || m_batchVerts.empty())
    {
        m_hasBatch = false;
        m_batchVerts.clear();
        return;
    }
    extern int ps2xGetGraphicsInternalScale();
    extern int ps2xGetGraphicsAnisoLevel();
    const uint32_t resScale = static_cast<uint32_t>(std::clamp(ps2xGetGraphicsInternalScale(), 1, 4));
    const DrawKey &k = m_batchKey;
    RenderTarget *rt = GetOrCreateRT(k.fbp, kDefaultRtW * resScale, kDefaultRtH * resScale);
    DepthTarget *dt = GetOrCreateDepth(k.zbp, kDefaultRtW * resScale, kDefaultRtH * resScale);
    if (!rt || !dt)
    {
        m_hasBatch = false;
        m_batchVerts.clear();
        return;
    }

    ID3D11ShaderResourceView *srv = GetOrUploadTexture(k);
    uint32_t srvRtScale = 1u;
    bool srvIsRt = false;
    if (srv)
    {
        for (const auto &kv : m_rts)
        {
            if (kv.second.srv == srv || kv.second.copySrv == srv)
            {
                srvIsRt = true;
                srvRtScale = std::max<uint32_t>(1u, kv.second.width / kDefaultRtW);
                break;
            }
        }
    }
    auto &fs = fastStates()[this];

    const size_t vertCount = m_batchVerts.size();
    D3D11_MAP vbMapType = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (fs.vbCursor + vertCount > kMaxBatchVerts)
    {
        fs.vbCursor = 0;
        vbMapType = D3D11_MAP_WRITE_DISCARD;
    }
    const UINT startVertex = static_cast<UINT>(fs.vbCursor);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_ctx->Map(m_vb, 0, vbMapType, 0, &mapped)))
    {
        std::memcpy(static_cast<GpuVertex *>(mapped.pData) + startVertex,
                    m_batchVerts.data(), vertCount * sizeof(GpuVertex));
        m_ctx->Unmap(m_vb, 0);
        fs.vbCursor += vertCount;
    }

    DrawConstants cb{};
    cb.rtW = static_cast<float>(kDefaultRtW);
    cb.rtH = static_cast<float>(kDefaultRtH);
    cb.texW = static_cast<float>(srvIsRt ? (k.tw * srvRtScale) : k.tw);
    cb.texH = static_cast<float>(srvIsRt ? (k.th * srvRtScale) : k.th);
    cb.fogR = k.fogR / 255.0f;
    cb.fogG = k.fogG / 255.0f;
    cb.fogB = k.fogB / 255.0f;
    cb.tme = (k.tme && srv) ? 1u : 0u;
    cb.fst = k.fst ? 1u : 0u;
    cb.fge = k.fge ? 1u : 0u;
    {
        extern int ps2xGetGraphicsFilterMode();
        const int fm = ps2xGetGraphicsFilterMode();
        cb.linear = (fm == 0) ? 0u : (k.linear ? 1u : 0u);
    }
    cb.tfx = k.tfx;
    cb.tcc = k.tcc;
    cb.wrapU = static_cast<uint32_t>(k.clamp & 3u);
    cb.wrapV = static_cast<uint32_t>((k.clamp >> 2) & 3u);
    cb.minU = static_cast<uint32_t>((k.clamp >> 4) & 0x3FFu) * srvRtScale;
    cb.maxU = static_cast<uint32_t>((k.clamp >> 14) & 0x3FFu) * srvRtScale + (srvRtScale - 1u);
    cb.minV = static_cast<uint32_t>((k.clamp >> 24) & 0x3FFu) * srvRtScale;
    cb.maxV = static_cast<uint32_t>((k.clamp >> 34) & 0x3FFu) * srvRtScale + (srvRtScale - 1u);
    if (srvIsRt && srvRtScale > 1u)
    {
        if (cb.wrapU == 0u) cb.wrapU = 1u;
        if (cb.wrapV == 0u) cb.wrapV = 1u;
    }
    cb.ate = static_cast<uint32_t>(k.test & 1u);
    cb.atst = static_cast<uint32_t>((k.test >> 1) & 7u);
    cb.aref = static_cast<uint32_t>((k.test >> 4) & 0xFFu);
    const uint32_t afail = static_cast<uint32_t>((k.test >> 12) & 3u);
    const bool needTwoPass = (cb.ate != 0u && cb.atst != 1u && afail != 0u);
    cb.isSelfAlias = (cb.ate != 0u && cb.atst != 1u) ? 0u : 2u; // 0=discard fail, 1=discard pass, 2=no discard
    cb.alphaFix = k.fix / 128.0f;
    cb.anisoLevel = static_cast<float>(std::clamp(ps2xGetGraphicsAnisoLevel(), 1, 16));
    cb.uvScale = srvIsRt ? static_cast<float>(srvRtScale) : 1.0f;
    static_assert(sizeof(DrawConstants) <= sizeof(fs.lastCbWords), "DrawConstants fits in cache");
    if (!fs.hasLastCb || std::memcmp(&cb, fs.lastCbWords, sizeof(cb)) != 0)
    {
        if (SUCCEEDED(m_ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            m_ctx->Unmap(m_cb, 0);
            std::memcpy(fs.lastCbWords, &cb, sizeof(cb));
            fs.hasLastCb = true;
        }
    }

    if (fs.lastVpW != rt->width || fs.lastVpH != rt->height)
    {
        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(rt->width);
        vp.Height = static_cast<float>(rt->height);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        m_ctx->RSSetViewports(1, &vp);
        fs.lastVpW = rt->width;
        fs.lastVpH = rt->height;
    }

    D3D11_RECT sc{};
    sc.left = std::clamp<LONG>(static_cast<LONG>(k.scX0 * resScale), 0, static_cast<LONG>(rt->width));
    sc.top = std::clamp<LONG>(static_cast<LONG>(k.scY0 * resScale), 0, static_cast<LONG>(rt->height));
    sc.right = std::clamp<LONG>(static_cast<LONG>((k.scX1 + 1u) * resScale), sc.left, static_cast<LONG>(rt->width));
    sc.bottom = std::clamp<LONG>(static_cast<LONG>((k.scY1 + 1u) * resScale), sc.top, static_cast<LONG>(rt->height));
    if (sc.left != fs.lastScL || sc.top != fs.lastScT || sc.right != fs.lastScR || sc.bottom != fs.lastScB)
    {
        m_ctx->RSSetScissorRects(1, &sc);
        fs.lastScL = sc.left; fs.lastScT = sc.top; fs.lastScR = sc.right; fs.lastScB = sc.bottom;
    }

    if (fs.lastRtv != rt->rtv || fs.lastDsv != dt->dsv)
    {
        m_ctx->OMSetRenderTargets(1, &rt->rtv, dt->dsv);
        fs.lastRtv = rt->rtv;
        fs.lastDsv = dt->dsv;
    }
    const float fixVal = std::clamp(k.fix / 128.0f, 0.0f, 1.0f);
    const float blendFactor[4] = {fixVal, fixVal, fixVal, fixVal};
    ID3D11BlendState *bs = GetOrCreateBlend(k);
    if (bs != fs.lastBlend || k.fix != fs.lastFix)
    {
        m_ctx->OMSetBlendState(bs, blendFactor, 0xFFFFFFFFu);
        fs.lastBlend = bs;
        fs.lastFix = k.fix;
    }
    ID3D11DepthStencilState *ds = GetOrCreateDepthState(k);
    if (ds != fs.lastDepth)
    {
        m_ctx->OMSetDepthStencilState(ds, 0);
        fs.lastDepth = ds;
    }

    if (!fs.pipelineBound)
    {
        const UINT stride = sizeof(GpuVertex);
        const UINT offset = 0;
        m_ctx->RSSetState(m_rs);
        m_ctx->IASetInputLayout(m_layout);
        m_ctx->IASetVertexBuffers(0, 1, &m_vb, &stride, &offset);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->VSSetShader(m_vs, nullptr, 0);
        m_ctx->VSSetConstantBuffers(0, 1, &m_cb);
        m_ctx->PSSetShader(m_ps, nullptr, 0);
        m_ctx->PSSetConstantBuffers(0, 1, &m_cb);
        fs.pipelineBound = true;
    }
    ID3D11ShaderResourceView *srvs[1] = {srv};
    m_ctx->PSSetShaderResources(0, 1, srvs);

    if (!needTwoPass)
    {
        m_ctx->Draw(static_cast<UINT>(vertCount), startVertex);
    }
    else
    {
        // Pass 1: pixels passing alpha test write color + Z normally (skip when ATST == NEVER).
        if (cb.atst != 0u)
        {
            m_ctx->Draw(static_cast<UINT>(vertCount), startVertex);
        }
        // Pass 2: pixels failing alpha test apply PS2 AFAIL (1=FB_ONLY, 2=ZB_ONLY, 3=RGB_ONLY).
        if (afail == 2u) // ZB_ONLY
        {
            if (k.zwrite)
            {
                DrawKey k2 = k;
                k2.fbMask = 0u;
                cb.isSelfAlias = 1u;
                if (SUCCEEDED(m_ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                {
                    std::memcpy(mapped.pData, &cb, sizeof(cb));
                    m_ctx->Unmap(m_cb, 0);
                    fs.hasLastCb = false;
                }
                ID3D11BlendState *bs2 = GetOrCreateBlend(k2);
                m_ctx->OMSetBlendState(bs2, blendFactor, 0xFFFFFFFFu);
                fs.lastBlend = bs2;
                m_ctx->Draw(static_cast<UINT>(vertCount), startVertex);
            }
        }
        else // afail == 1 (FB_ONLY) or 3 (RGB_ONLY)
        {
            DrawKey k2 = k;
            k2.zwrite = false;
            if (afail == 3u)
                k2.fbMask &= ~8u;
            cb.isSelfAlias = 1u;
            if (SUCCEEDED(m_ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                std::memcpy(mapped.pData, &cb, sizeof(cb));
                m_ctx->Unmap(m_cb, 0);
                fs.hasLastCb = false;
            }
            ID3D11BlendState *bs2 = GetOrCreateBlend(k2);
            ID3D11DepthStencilState *ds2 = GetOrCreateDepthState(k2);
            m_ctx->OMSetBlendState(bs2, blendFactor, 0xFFFFFFFFu);
            m_ctx->OMSetDepthStencilState(ds2, 0);
            fs.lastBlend = bs2;
            fs.lastDepth = ds2;
            m_ctx->Draw(static_cast<UINT>(vertCount), startVertex);
        }
    }
    rt->writtenByGpu = true;
    if (gpuStatsEnabled() && k.fbp == 0u && k.tme)
    {
        static int s_cLog = 0;
        if (s_cLog < 3 && m_batchVerts.size() >= 6)
        {
            ++s_cLog;
            const auto &a = m_batchVerts[0];
            const auto &d = m_batchVerts[4];
            std::fprintf(stderr, "[GS-D3D11] copy0 srv=%p tfx=%u tcc=%u fbm=0x%x ate=%u atst=%u aref=%u afail=%u wrap=(%u,%u) minMaxU=(%u,%u) minMaxV=(%u,%u) v0=(%.1f,%.1f) uv0=(%.1f,%.1f) v3=(%.1f,%.1f) uv3=(%.1f,%.1f)\n",
                         static_cast<void *>(srv), k.tfx, k.tcc, k.fbMask, cb.ate, cb.atst, cb.aref, cb.isSelfAlias,
                         cb.wrapU, cb.wrapV, cb.minU, cb.maxU, cb.minV, cb.maxV,
                         a.x, a.y, a.s, a.t, d.x, d.y, d.s, d.t);
        }
    }
    if (gpuStatsEnabled() && k.tbp0 == 13120u)
    {
        static int s_uLog = 0;
        if (s_uLog < 4)
        {
            ++s_uLog;
            const auto &v0 = m_batchVerts[0];
            std::fprintf(stderr, "[GS-D3D11] draw13120 fbp=%u zbp=%u zpsm=%u tme=%u fst=%u tpsm=%u tw=%u th=%u abe=%u ate=%u atst=%u aref=%u zt=%u fbm=0x%x sc=(%ld,%ld-%ld,%ld) v0=(%.1f,%.1f,%.9g) col=(%.2f,%.2f,%.2f,%.2f) stq=(%.2f,%.2f,%.2f) n=%zu\n",
                         k.fbp, k.zbp, k.zpsm, k.tme ? 1u : 0u, k.fst ? 1u : 0u, k.tpsm, k.tw, k.th,
                         k.abe ? 1u : 0u, cb.ate, cb.atst, cb.aref, k.ztest, k.fbMask,
                         sc.left, sc.top, sc.right, sc.bottom,
                         v0.x, v0.y, v0.z, v0.r, v0.g, v0.b, v0.a, v0.s, v0.t, v0.q, m_batchVerts.size());
        }
    }
    if (gpuStatsEnabled())
    {
        static int s_dLog = 0;
        if (s_dLog < 8)
        {
            ++s_dLog;
            const auto &v0 = m_batchVerts[0];
            std::fprintf(stderr, "[GS-D3D11] draw fbp=%u zbp=%u tme=%u fst=%u tpsm=%u tw=%u th=%u tbp0=%u cbp=%u abe=%u zt=%u sc=(%ld,%ld-%ld,%ld) v0=(%.1f,%.1f,%.3f) col=(%.2f,%.2f,%.2f,%.2f) stq=(%.2f,%.2f,%.2f) n=%zu\n",
                         k.fbp, k.zbp, k.tme ? 1u : 0u, k.fst ? 1u : 0u, k.tpsm, k.tw, k.th, k.tbp0, k.cbp,
                         k.abe ? 1u : 0u, k.ztest, sc.left, sc.top, sc.right, sc.bottom,
                         v0.x, v0.y, v0.z, v0.r, v0.g, v0.b, v0.a, v0.s, v0.t, v0.q, m_batchVerts.size());
        }
    }
    ID3D11ShaderResourceView *nullSrv[1] = {nullptr};
    m_ctx->PSSetShaderResources(0, 1, nullSrv);

    ++m_statDraws;
    m_hasBatch = false;
    m_batchVerts.clear();
}

void GSD3D11Backend::ClearNow(const GSContext &context, uint32_t rgba)
{
    FlushBatch();
    extern int ps2xGetGraphicsInternalScale();
    const uint32_t resScale = static_cast<uint32_t>(std::clamp(ps2xGetGraphicsInternalScale(), 1, 4));
    RenderTarget *rt = GetOrCreateRT(context.frame.fbp, kDefaultRtW * resScale, kDefaultRtH * resScale);
    DepthTarget *dt = GetOrCreateDepth(context.zbuf.zbp, kDefaultRtW * resScale, kDefaultRtH * resScale);
    if (rt)
    {
        const float col[4] = {
            (rgba & 0xFFu) / 255.0f,
            ((rgba >> 8) & 0xFFu) / 255.0f,
            ((rgba >> 16) & 0xFFu) / 255.0f,
            ((rgba >> 24) & 0xFFu) / 255.0f,
        };
        m_ctx->ClearRenderTargetView(rt->rtv, col);
    }
    if (dt)
        m_ctx->ClearDepthStencilView(dt->dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
}

PresentationFrame GSD3D11Backend::Present(const GSPresentationRequest &request)
{
    if (!m_async)
    {
        FlushBatch();
        return PresentNow(request);
    }
    // Non-blocking: return the latest captured frame from RunQueue() so the UI thread never freezes.
    std::lock_guard<std::mutex> pl(m_presentMutex);
    return m_lastFrame;
}

PresentationFrame GSD3D11Backend::PresentNow(const GSPresentationRequest &request)
{
    PresentationFrame out{};
    if (!m_ready)
        return out;

    uint32_t fbp = 0;
    uint64_t displayReg = 0;
    if (request.hasPreferredSource)
    {
        fbp = request.preferredSource.fbp;
        displayReg = (request.pmode & 1ull) ? request.display1 : request.display2;
    }
    else if (request.pmode & 1ull)
    {
        fbp = static_cast<uint32_t>(request.dispfb1 & 0x1FFu);
        displayReg = request.display1;
    }
    else if (request.pmode & 2ull)
    {
        fbp = static_cast<uint32_t>(request.dispfb2 & 0x1FFu);
        displayReg = request.display2;
    }

    auto it = m_rts.find(fbp);
    if (it == m_rts.end() && !m_rts.empty())
        it = m_rts.begin();
    if (it == m_rts.end())
        return out;

    const RenderTarget &rt = it->second;
    const uint32_t rtScaleX = std::max<uint32_t>(1u, rt.width / kDefaultRtW);
    const uint32_t rtScaleY = std::max<uint32_t>(1u, rt.height / kDefaultRtH);
    uint32_t dispW = rt.width;
    uint32_t dispH = rt.height;
    if (displayReg != 0ull)
    {
        const uint32_t magh = static_cast<uint32_t>((displayReg >> 23) & 0xFu) + 1u;
        const uint32_t magv = static_cast<uint32_t>((displayReg >> 27) & 0x3u) + 1u;
        const uint32_t dw = static_cast<uint32_t>((displayReg >> 32) & 0xFFFu) + 1u;
        const uint32_t dh = static_cast<uint32_t>((displayReg >> 44) & 0x7FFu) + 1u;
        const uint32_t cw = (dw / magh) * rtScaleX;
        const uint32_t ch = (dh / magv) * rtScaleY;
        if (cw >= 64u && cw <= rt.width) dispW = cw;
        if (ch >= 64u && ch <= rt.height) dispH = ch;
    }
    if (!m_staging || m_stagingW != rt.width || m_stagingH != rt.height)
    {
        safeRelease(m_staging);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = rt.width;
        td.Height = rt.height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_staging)))
            return out;
        m_stagingW = rt.width;
        m_stagingH = rt.height;
    }

    m_ctx->CopyResource(m_staging, rt.tex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_ctx->Map(m_staging, 0, D3D11_MAP_READ, 0, &mapped)))
    {
        const uint32_t outW = (dispW > 0u && dispW <= rt.width) ? dispW : rt.width;
        const uint32_t outH = (dispH > 0u && dispH <= rt.height) ? dispH : rt.height;
        const uint32_t rowStride = std::max<uint32_t>(kDefaultRtW, outW);
        out.width = outW;
        out.height = outH;
        out.displayFbp = fbp;
        out.sourceFbp = fbp;
        out.pixels.assign(static_cast<size_t>(rowStride) * outH * 4u, 0u);
        const uint8_t *src = static_cast<const uint8_t *>(mapped.pData);
        const bool titleComposite = ps2xHdTitleLoopIsActive();
        for (uint32_t y = 0; y < outH; ++y)
        {
            uint8_t *dstRow = out.pixels.data() + static_cast<size_t>(y) * rowStride * 4u;
            std::memcpy(dstRow, src + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(outW) * 4u);
            if (titleComposite)
            {
                for (uint32_t x = 0; x < outW; ++x)
                {
                    const uint8_t r = dstRow[x * 4u + 0u];
                    const uint8_t g = dstRow[x * 4u + 1u];
                    const uint8_t b = dstRow[x * 4u + 2u];
                    const uint32_t m = std::max<uint32_t>({r, g, b});
                    dstRow[x * 4u + 3u] = (m <= 3u) ? 0u : static_cast<uint8_t>(std::min<uint32_t>(255u, m * 8u));
                }
            }
            else
            {
                for (uint32_t x = 0; x < outW; ++x)
                    dstRow[x * 4u + 3u] = 255u;
            }
        }
        m_ctx->Unmap(m_staging, 0);
    }

    ++m_frameCounter;
    if (gpuStatsEnabled())
    {
        static auto s_last = std::chrono::steady_clock::now();
        static uint64_t s_frames = 0;
        ++s_frames;
        const auto now = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(now - s_last).count();
        if (sec >= 2.0)
        {
            std::fprintf(stderr, "[gs-d3d11] fps=%.1f draws/s=%.0f tris/s=%.0f texUploads/s=%.0f rts=%zu texCache=%zu fbp=%u/%u q=%zu\n",
                         s_frames / sec, m_statDraws / sec, m_statTris / sec, m_statTexUploads / sec,
                         m_rts.size(), fastStates()[this].l2Tex.size(), fbp, it->first,
                         m_queue.size());
            std::fflush(stderr);
            s_last = now;
            s_frames = 0;
            m_statDraws = 0;
            m_statTris = 0;
            m_statTexUploads = 0;
        }
    }
    return out;
}

#if !defined(AB_RELEASE_NO_DEV_CONSOLE)
void ps2xDevWaitD3D11Idle()
{
    if (GSD3D11Backend *b = g_activeD3D11Backend.load(std::memory_order_acquire))
        b->Sync(GSSyncReason::Reset);
}

void ps2xDevReloadD3D11Vram()
{
    if (GSD3D11Backend *b = g_activeD3D11Backend.load(std::memory_order_acquire))
    {
        g_d3d11ForceVramReload.store(true, std::memory_order_release);
        b->TextureFlush();
        b->Sync(GSSyncReason::Reset);
    }
}
#endif

#endif // _WIN32
