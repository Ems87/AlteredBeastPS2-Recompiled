#pragma once

#if defined(_WIN32)

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <atomic>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11VertexShader;
struct ID3D11PixelShader;
struct ID3D11InputLayout;
struct ID3D11Buffer;
struct ID3D11RasterizerState;
struct ID3D11SamplerState;
struct ID3D11Texture2D;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;
struct ID3D11BlendState;
struct ID3D11DepthStencilState;

class GSD3D11Backend final : public GSRasterBackend
{
public:
    GSD3D11Backend();
    ~GSD3D11Backend() override;

    bool IsAvailable() const { return m_ready; }
    void SetDisplayRegisters(const GSRegisters *regs) { m_displayRegs = regs; }
    void SetAsync(bool enabled);

    void Initialize(uint8_t *vram, uint32_t vramSize) override;
    void Reset() override;

    void Submit(const GSPrimitiveBatch &batch) override;
    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;

    void BeginTransfer(const GSTransferCommand &command) override;
    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;

    void Flush() override;
    void TextureFlush() override;
    void Sync(GSSyncReason reason) override;
    PresentationFrame Present(const GSPresentationRequest &request) override;

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
    void SnapshotVram(std::vector<uint8_t> &out) const override;
    GSTransferSnapshot GetTransferSnapshot() const override;

private:
    struct GpuVertex
    {
        float x, y, z;
        float r, g, b, a;
        float s, t, q;
        float fog;
    };

    struct DrawKey
    {
        uint32_t fbp = 0;
        uint32_t fbw = 10;
        uint8_t fpsm = 0;
        uint32_t zbp = 0;
        uint8_t zpsm = 0;
        bool zwrite = true;
        uint8_t ztest = 2; // 0=never, 1=always, 2=gequal, 3=greater
        bool abe = false;
        uint8_t asel = 0, bsel = 1, csel = 0, dsel = 1, fix = 0;
        bool pabe = false;
        uint8_t fbMask = 0xF; // bit0 r, bit1 g, bit2 b, bit3 a
        bool tme = false;
        bool fst = false;
        bool fge = false;
        bool linear = false;
        uint8_t tfx = 0;
        uint8_t tcc = 1;
        uint32_t tbp0 = 0;
        uint8_t tbw = 1;
        uint8_t tpsm = 0;
        uint16_t tw = 1, th = 1;
        uint32_t cbp = 0;
        uint8_t cpsm = 0;
        uint8_t csm = 0;
        uint8_t csa = 0;
        uint64_t clamp = 0;
        uint64_t test = 0;
        uint8_t fogR = 0, fogG = 0, fogB = 0;
        uint16_t scX0 = 0, scY0 = 0, scX1 = 639, scY1 = 511;
        uint16_t ofx = 0, ofy = 0;
        bool operator==(const DrawKey &o) const;
    };

    struct RenderTarget
    {
        ID3D11Texture2D *tex = nullptr;
        ID3D11RenderTargetView *rtv = nullptr;
        ID3D11ShaderResourceView *srv = nullptr;
        ID3D11Texture2D *copyTex = nullptr;
        ID3D11ShaderResourceView *copySrv = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        bool writtenByGpu = false;
    };

    struct DepthTarget
    {
        ID3D11Texture2D *tex = nullptr;
        ID3D11DepthStencilView *dsv = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    struct CachedTexture
    {
        ID3D11Texture2D *tex = nullptr;
        ID3D11ShaderResourceView *srv = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t vramGen = 0;
        uint64_t clutGen = 0;
        uint64_t lastUsedFrame = 0;
    };

    struct Command
    {
        enum class Kind : uint8_t
        {
            Submit,
            SubmitBatch,
            LoadClut,
            BeginTransfer,
            UploadImage,
            Flush,
            TextureFlush,
            Clear,
            Present,
            Reset
        };
        Kind kind = Kind::Submit;
        GSPrimitiveBatch batch{};
        std::vector<GSPrimitiveBatch> batches;
        GSTex0Reg tex0{};
        GSTexClutReg texclut{};
        GSTransferCommand transfer{};
        std::vector<uint8_t> data;
        GSContext context{};
        uint32_t rgba = 0;
        GSPresentationRequest presentReq{};
    };

    bool InitD3D11();
    void ShutdownD3D11();
    void RunQueue();
    void Execute(Command &cmd);
    void StartAsync();
    void StopAsync();
    void Enqueue(Command &&cmd);
    void FlushPendingSubmits();
    void WaitQueue();

    void SubmitNow(const GSPrimitiveBatch &batch);
    void LoadClutNow(const GSTex0Reg &tex0, const GSTexClutReg &texclut);
    void BeginTransferNow(const GSTransferCommand &cmd);
    void UploadImageNow(const uint8_t *data, uint32_t sizeBytes);
    void FlushBatch();
    void ClearNow(const GSContext &context, uint32_t rgba);
    PresentationFrame PresentNow(const GSPresentationRequest &request);

    RenderTarget *GetOrCreateRT(uint32_t fbp, uint32_t width, uint32_t height);
    DepthTarget *GetOrCreateDepth(uint32_t zbp, uint32_t width, uint32_t height);
    ID3D11ShaderResourceView *GetOrUploadTexture(const DrawKey &key);
    ID3D11BlendState *GetOrCreateBlend(const DrawKey &key);
    ID3D11DepthStencilState *GetOrCreateDepthState(const DrawKey &key);
    void BumpPageGen(uint32_t startByte, uint32_t byteCount);
    uint64_t SpanPageGen(uint32_t tbp0, uint32_t tbw, uint32_t psm, uint32_t w, uint32_t h) const;

    bool m_ready = false;
    uint8_t *m_vram = nullptr;
    uint32_t m_vramSize = 0;
    const GSRegisters *m_displayRegs = nullptr;

    // Authoritative transfer/CLUT state
    GSTransferCommand m_transfer{};
    GSTransferSnapshot m_transferState{};
    std::vector<uint8_t> m_localToHostBuffer;
    std::vector<uint8_t> m_uploadCarry;
    uint8_t m_clut[1024]{}; // 256 RGBA8 entries
    uint64_t m_clutGen = 1;
    uint64_t m_cachedClutGen = 0;
    uint64_t m_cachedClutHash256[16]{};
    uint64_t m_cachedClutHash16[16]{};
    uint64_t m_frameCounter = 1;
    std::array<uint64_t, 512> m_pageGen{};

    // D3D11 objects
    ID3D11Device *m_device = nullptr;
    ID3D11DeviceContext *m_ctx = nullptr;
    ID3D11VertexShader *m_vs = nullptr;
    ID3D11PixelShader *m_ps = nullptr;
    ID3D11InputLayout *m_layout = nullptr;
    ID3D11Buffer *m_vb = nullptr;
    ID3D11Buffer *m_cb = nullptr;
    ID3D11RasterizerState *m_rs = nullptr;
    ID3D11SamplerState *m_samplerPoint = nullptr;
    ID3D11SamplerState *m_samplerLinear = nullptr;
    ID3D11Texture2D *m_staging = nullptr;
    uint32_t m_stagingW = 0;
    uint32_t m_stagingH = 0;

    std::unordered_map<uint32_t, RenderTarget> m_rts;
    std::unordered_map<uint32_t, DepthTarget> m_depths;
    std::unordered_map<uint64_t, CachedTexture> m_texCache;
    std::unordered_map<uint64_t, ID3D11BlendState *> m_blendCache;
    std::unordered_map<uint32_t, ID3D11DepthStencilState *> m_depthStateCache;

    // Pending batch
    DrawKey m_batchKey{};
    bool m_hasBatch = false;
    std::vector<GpuVertex> m_batchVerts;
    static constexpr size_t kMaxBatchVerts = 65536;

    // Producer-side staging buffer to avoid per-triangle queue mutex locks
    std::mutex m_submitMutex;
    std::vector<GSPrimitiveBatch> m_pendingSubmits;
    static constexpr size_t kSubmitBatchSize = 512;

    // Async queue
    bool m_async = false;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    mutable std::mutex m_qMutex;
    std::condition_variable m_qReady;
    std::condition_variable m_qIdle;
    std::deque<Command> m_queue;
    bool m_executing = false;
    std::atomic<int> m_lastCmdKind{-1};
    mutable std::mutex m_vramMutex;
    PresentationFrame m_lastFrame;
    std::mutex m_presentMutex;
    bool m_presentPending = false;
    uint64_t m_presentSeq = 0;
    uint64_t m_presentDoneSeq = 0;
    uint64_t m_lastQueuedVSync = ~0ull;
    GSPresentationRequest m_presentReq{};
    std::condition_variable m_presentDone;

    // Stats (when PS2X_GS_STATS=1)
    uint64_t m_statDraws = 0;
    uint64_t m_statTris = 0;
    uint64_t m_statTexUploads = 0;
};

#endif // _WIN32
