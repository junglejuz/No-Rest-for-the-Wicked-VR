#include "xr_host.h"
#include "menu_place.hpp"
#include "tick_clock.hpp"
#include "log.h"

#include <d3dcompiler.h>
#include <dxgi.h>
#include <d3d11_4.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

namespace {

struct V3 { float x, y, z; };

static V3 RotateQ(const XrQuaternionf& q, V3 v) {
    V3 t{
        2.0f * (q.y * v.z - q.z * v.y),
        2.0f * (q.z * v.x - q.x * v.z),
        2.0f * (q.x * v.y - q.y * v.x)
    };
    return {
        v.x + q.w * t.x + (q.y * t.z - q.z * t.y),
        v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
        v.z + q.w * t.z + (q.x * t.y - q.y * t.x)
    };
}

// Compute 4 clip-space corners (TL, TR, BL, BR) of a world-space rectangle seen from eye pose + FOV
static void ProjectRectCorners(float cx, float cy, float cz, float w, float h, float qy, float qw,
                               const XrPosef& eye, const XrFovf& fov, float out[16]) {
    XrQuaternionf turn{0.0f, qy, 0.0f, qw};
    XrQuaternionf inv{-eye.orientation.x, -eye.orientation.y, -eye.orientation.z, eye.orientation.w};
    float hw = w * 0.5f, hh = h * 0.5f;
    const V3 local[4] = {{-hw, hh, 0}, {hw, hh, 0}, {-hw, -hh, 0}, {hw, -hh, 0}};
    float l = tanf(fov.angleLeft), r = tanf(fov.angleRight), u = tanf(fov.angleUp), d = tanf(fov.angleDown);
    const float n = 0.05f, f = 100.0f;
    for (int i = 0; i < 4; i++) {
        V3 rw = RotateQ(turn, local[i]);
        V3 rel{cx + rw.x - eye.position.x, cy + rw.y - eye.position.y, cz + rw.z - eye.position.z};
        V3 v = RotateQ(inv, rel);
        out[i * 4 + 0] = (2.0f * v.x + (l + r) * v.z) / (r - l);
        out[i * 4 + 1] = (2.0f * v.y + (u + d) * v.z) / (u - d);
        out[i * 4 + 2] = (f / (f - n)) * (-v.z) - (f * n) / (f - n);
        out[i * 4 + 3] = -v.z;
    }
}

// Contrast-adaptive sharpening shader (AMD FidelityFX CAS idea, MIT)
static const char* kCasShader = R"(
Texture2D src : register(t0);
SamplerState linearPic : register(s0);
cbuffer Params : register(b0) { float amount; float texelX; float texelY; float flip; float4 xf; float4 grade; }; // grade = brightness, contrast, colour strength (1 = unchanged); flip: +1 = upside down (Unity RT), +2 = mirror; xf = (sx, ox, sy, oy) window mapping
void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) {
    uv = float2((id << 1) & 2, id & 2);
    pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}
float4 ps(float4 pos : SV_Position, float2 uvIn : TEXCOORD0) : SV_Target {
    // window mapping in upright ndc (x right, y up), then back to texture uv
    float2 ndc = float2(uvIn.x * 2.0 - 1.0, 1.0 - uvIn.y * 2.0);
    ndc = float2(ndc.x * xf.x + xf.y, ndc.y * xf.z + xf.w);
    float2 uv = float2((ndc.x + 1.0) * 0.5, (1.0 - ndc.y) * 0.5);
    if (any(uv < 0.0) || any(uv > 1.0)) return float4(0, 0, 0, 1);
    uint fl = (uint)flip;
    if (fl & 1) uv.y = 1.0 - uv.y;
    if (fl & 2) uv.x = 1.0 - uv.x;
    float3 c = src.Sample(linearPic, uv).rgb;
    float3 n = src.Sample(linearPic, uv + float2(0, -texelY)).rgb;
    float3 s = src.Sample(linearPic, uv + float2(0,  texelY)).rgb;
    float3 e = src.Sample(linearPic, uv + float2( texelX, 0)).rgb;
    float3 w = src.Sample(linearPic, uv + float2(-texelX, 0)).rgb;
    float3 lo = min(c, min(n, min(s, min(e, w))));
    float3 hi = max(c, max(n, max(s, max(e, w))));
    float3 room = saturate(min(lo, 1.0 - hi) / max(hi, 0.0001));
    float3 weight = sqrt(room) * (-1.0 / lerp(8.0, 5.0, amount)) * saturate(amount * 8.0);   // really off at 0
    float3 result = (c + (n + s + e + w) * weight) / (1.0 + 4.0 * weight);
    result = (saturate(result) - 0.5) * grade.y + 0.5;
    result = lerp(dot(result, float3(0.2126, 0.7152, 0.0722)).xxx, result, grade.z) * grade.x;
    return float4(saturate(result), 1.0);
}
)";

// Perspective-correct stage / menu quad shader inside full-view eye projection swapchain
static const char* kStageShader = R"(
Texture2D src : register(t0);
SamplerState linearClamp : register(s0);
cbuffer Stage : register(b0) { float4 corner[4]; float4 tint; float4 hud; float4 srcRect; float4 card; float4 anch[24]; }; // hud.x > 0 grid shrink; hud.y > 0 = sample srcRect (HUD element)
void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) {
    uv = float2(id & 1, id >> 1);
    pos = corner[id];
}
float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    if (hud.y > 0.0) uv = srcRect.xy + uv * srcRect.zw;
    if (card.x > 1.0) {   // several world pieces share this sheet: each part belongs to the nearest one
        int me = (int)card.y; float2 q = uv * float2(card.z, 1.0); float dm = dot(q - anch[me].xy, q - anch[me].xy);
        for (int i = 0; i < (int)card.x; i++) if (i != me) { float2 d = q - anch[i].xy; float dd = dot(d, d); if (dd < dm || (dd == dm && i < me)) discard; }
    }
    if (hud.y > 0.0) { }
    else if (hud.x > 0.0) {
        // HUD: shrink every element toward its own anchor (3x3 grid: corners, edge middles, centre) - NrtwVR HUDANCHOR
        float2 r = float2(uv.x < 1.0/3.0 ? 0.0 : (uv.x > 2.0/3.0 ? 2.0 : 1.0), uv.y < 1.0/3.0 ? 0.0 : (uv.y > 2.0/3.0 ? 2.0 : 1.0));
        float2 a = r * 0.5;
        float2 q = a + (uv - a) / hud.x;
        float2 lo = r / 3.0, hi = (r + 1.0) / 3.0;
        if (any(q < lo) || any(q > hi)) return float4(0, 0, 0, 0);
        uv = q;
    }
    float4 col = src.Sample(linearClamp, uv);
    if (tint.a > 1.5) { float k = saturate(max(col.r, max(col.g, col.b)) * 4.0); return float4(col.rgb * tint.rgb, k); } // black = see-through
    return float4(col.rgb * tint.rgb, tint.a > 0.5 ? col.a : 1.0);
}
)";

static bool SaveTexBmp(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const std::string& path) {
    if (!dev || !ctx || !tex) return false;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stg))) return false;
    ctx->CopySubresourceRegion(stg, 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE map{};
    bool ok = false;
    if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map)) && map.pData) {
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "wb") == 0 && f) {
            int w = (int)td.Width, h = (int)td.Height;
            int pad = (4 - (w * 3) % 4) % 4;
            int stride = w * 3 + pad;
            BITMAPFILEHEADER fh{};
            BITMAPINFOHEADER ih{};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(ih);
            fh.bfSize = fh.bfOffBits + stride * h;
            ih.biSize = sizeof(ih);
            ih.biWidth = w;
            ih.biHeight = -h;
            ih.biPlanes = 1;
            ih.biBitCount = 24;
            fwrite(&fh, 1, sizeof(fh), f);
            fwrite(&ih, 1, sizeof(ih), f);
            std::vector<uint8_t> row(stride, 0);
            for (int y = 0; y < h; y++) {
                const uint8_t* src = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
                for (int x = 0; x < w; x++) {
                    row[x * 3 + 0] = src[x * 4 + 2];
                    row[x * 3 + 1] = src[x * 4 + 1];
                    row[x * 3 + 2] = src[x * 4 + 0];
                }
                fwrite(row.data(), 1, stride, f);
            }
            fclose(f);
            ok = true;
        }
        ctx->Unmap(stg, 0);
    }
    stg->Release();
    return ok;
}

} // namespace

struct XrHost::Impl {
    static constexpr int kMaxHold = 7;      // longest delay between a picture's own tick and showing it
    static constexpr int kRingSlots = 10;   // shown + up to 7 waiting + being written, and one spare
    static constexpr int kMenuW = 1440;
    static constexpr int kMenuH = 1080;

    std::string modDir;
    VrConfig cfg;
    mutable std::mutex cfgMtx;
    MenuDrawFn menuDrawFn;

    std::atomic<bool> stopFlag{false};
    std::atomic<int> state{0}; // 0=Off, 1=Starting, 2=Ready, 3=Failed
    std::atomic<bool> wantRecenter{true};
    std::atomic<bool> wantResizeRing{false};
    std::atomic<int> pendingStageW{0};
    std::atomic<int> pendingStageH{0};

    std::mutex dumpMtx;
    std::string dumpBasePath;
    std::atomic<bool> wantDump{false};

    std::thread xrThread;

    // OpenXR handles & function pointers
    HMODULE loader = nullptr;
    PFN_xrGetInstanceProcAddr gipa = nullptr;
    XrInstance inst = XR_NULL_HANDLE;
    XrSystemId sys = XR_NULL_SYSTEM_ID;
    XrSession sess = XR_NULL_HANDLE;
    XrSpace space = XR_NULL_HANDLE;
    bool supportsAlphaBlend = false;
    bool isVirtualDesktop = false;
    bool isSteamVR = false;
    std::string runtimeName;
    std::string systemName;
    std::string statusText;

    PFN_xrPollEvent p_poll = nullptr;
    PFN_xrBeginSession p_beginSession = nullptr;
    PFN_xrEndSession p_endSession = nullptr;
    PFN_xrWaitFrame p_waitFrame = nullptr;
    PFN_xrBeginFrame p_beginFrame = nullptr;
    PFN_xrEndFrame p_endFrame = nullptr;
    PFN_xrLocateViews p_locate = nullptr;
    PFN_xrCreateSwapchain p_createSwap = nullptr;
    PFN_xrDestroySwapchain p_destroySwap = nullptr;
    PFN_xrEnumerateSwapchainImages p_enumImages = nullptr;
    PFN_xrAcquireSwapchainImage p_acquire = nullptr;
    PFN_xrWaitSwapchainImage p_waitImage = nullptr;
    PFN_xrReleaseSwapchainImage p_release = nullptr;
    PFN_xrDestroyInstance p_destroyInst = nullptr;

    // XR-side D3D11 device & resources
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    int64_t swapFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    int recW = 0, recH = 0;

    struct Swap {
        XrSwapchain handle = XR_NULL_HANDLE;
        std::vector<XrSwapchainImageD3D11KHR> images;
        std::vector<ID3D11RenderTargetView*> rtvs;
    };
    Swap projSwap[2];   // Full-view eye swapchains (Steady mode)
    Swap quadSwap[2];   // Per-eye stage quad swapchains (Floating Panel mode)
    Swap menuSwap;      // Optional quad swapchain for Floating Panel mode menu

    // Shaders & states on XR D3D11 device
    ID3D11VertexShader* casVs = nullptr;
    ID3D11PixelShader* casPs = nullptr;
    ID3D11Buffer* casCb = nullptr;
    ID3D11SamplerState* pointSamp = nullptr;
    ID3D11Texture2D* sharpTex[2] = {};
    ID3D11RenderTargetView* sharpRtv[2] = {};
    ID3D11ShaderResourceView* sharpSrv[2] = {};

    ID3D11VertexShader* stageVs = nullptr;
    ID3D11PixelShader* stagePs = nullptr;
    ID3D11Buffer* stageCb = nullptr;
    ID3D11SamplerState* linearSamp = nullptr;
    ID3D11RasterizerState* noCull = nullptr;
    ID3D11BlendState* alphaBlend = nullptr;
    ID3D11BlendState* premulBlend = nullptr;

    // Menu offscreen texture on XR device
    ID3D11Texture2D* menuTex = nullptr;
    ID3D11RenderTargetView* menuRtv = nullptr;
    ID3D11ShaderResourceView* menuSrv = nullptr;

    // Game HUD sheet (NrtwVR M3): one shared texture, latest wins; drawn as its own panel in front of the stage
    std::mutex hudMtx;
    static constexpr int kSheets = XrHost::kHudSheets;   // 0 = fixed HUD, 1 / 2 = pieces that belong to something in the world, 3 = health bar
    // one set per ring slot: a prompt must be shown with the very picture it was placed on
    struct HudSet { ID3D11Texture2D* xr[kSheets] = {}; ID3D11ShaderResourceView* srv[kSheets] = {}; HANDLE shared[kSheets] = {}; ID3D11Texture2D* game[kSheets] = {}; bool has[kSheets] = {};
        int useW = 0, useH = 0; bool page = false; };   // the part of sheet 0 in use (a menu page has the eye picture's size, the HUD its own)
    HudSet hud[kRingSlots]; ID3D11Device* hudOpenedDev = nullptr; int hudLatest = 0; int hudOf[kRingSlots] = {};   // hudOf: which set goes with a pair
    int hudW = 0, hudH = 0, hud0W = 0, hud0H = 0;   // hud0: sheet 0, big enough for the HUD and for a menu page
    std::atomic<int> hudPendW{0}, hudPendH{0}, hudPend0W{0}, hudPend0H{0};
    std::atomic<bool> wantHudResize{false};
    std::atomic<uint64_t> hudCopies{0};
    std::atomic<DWORD> hudLastTick{0};
    // HUD element layout (NrtwVR HUDELEMENTS): boxes of separate HUD elements found in the sheet (upright uv, y down)

    void ReleaseHud() {
        for (HudSet& u : hud) for (int i = 0; i < kSheets; i++) {
            if (u.srv[i]) u.srv[i]->Release(); if (u.xr[i]) u.xr[i]->Release(); if (u.game[i]) u.game[i]->Release();
            u.srv[i] = nullptr; u.xr[i] = nullptr; u.game[i] = nullptr; u.shared[i] = nullptr; u.has[i] = false;
        }
        hudOpenedDev = nullptr;
    }
    void CreateHudTexture(int w, int h, int w0, int h0) {
        std::lock_guard<std::mutex> lk(hudMtx);
        hudW = hudH = hud0W = hud0H = 0;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = (swapFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
        ReleaseHud();
        for (HudSet& u : hud) for (int i = 0; i < kSheets; i++) {
            td.Width = (UINT)(i ? w : w0); td.Height = (UINT)(i ? h : h0);
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &u.xr[i]))) { rlog::Write("XR HUD texture %d %dx%d failed", i, w, h); return; }
            dev->CreateShaderResourceView(u.xr[i], &sv, &u.srv[i]);
            IDXGIResource* res = nullptr;
            if (SUCCEEDED(u.xr[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&res))) { res->GetSharedHandle(&u.shared[i]); res->Release(); }
        }
        for (HudSet& u : hud) { u.useW = w0; u.useH = h0; u.page = false; }
        hudW = w; hudH = h; hud0W = w0; hud0H = h0;
        rlog::Write("XR HUD sheet ready %dx%d, menu pages up to %dx%d", w, h, w0, h0);
    }
    // the part of sheet 0 this set uses, half a pixel in from the edge
    void UsedPart(const HudSet& u, float r[4]) const { r[0] = 0.5f / hud0W; r[1] = 0.5f / hud0H; r[2] = (u.useW - 1.0f) / hud0W; r[3] = (u.useH - 1.0f) / hud0H; }

    // 4-slot shared texture ring (created on XR device, opened on Unity's D3D11 device)
    struct RingSlot {
        ID3D11Texture2D* xrTex[2] = {};
        ID3D11ShaderResourceView* xrSrv[2] = {};
        HANDLE sharedHandle[2] = {};
        ID3D11Texture2D* gameTex[2] = {}; // opened on Unity's ID3D11Device
        XrFramePose pose{};
        uint64_t seq = 0, done = 0;   // done: the fence value the graphics card reaches when this pair is finished
        bool valid = false;
    };
    ID3D11Fence* doneFence = nullptr; uint64_t doneNext = 0;   // on the game's device, both under ringMtx
    bool Done(const RingSlot& q) const { return !doneFence || doneFence->GetCompletedValue() >= q.done; }
    std::mutex ringMtx;
    RingSlot ring[kRingSlots];
    int ringW = 0, ringH = 0;
    int ringWriteIdx = 0;
    int ringLatestIdx = -1;
    uint64_t ringWriteSeq = 0;
    ID3D11Device* openedGameDev = nullptr;

    // Pacing & latest pose shared between XR thread and Game main thread
    std::mutex poseMtx;
    std::condition_variable frameReadyCv;
    XrFramePose latestPose{};
    uint64_t latestFrameSeq = 0;
    uint64_t consumedFrameSeq = 0;
    uint64_t consumedTick = 0; TickClock clock;
    // which pair to show: always the same number of ticks after its own tick
    std::atomic<int> holdWant{-1}, holdNow{2}; int ageN = 0, ages[kMaxHold + 1] = {}, calm = 0; uint64_t agedSeq = 0; std::atomic<uint64_t> onTime{0}, lateShown{0};
    int shownIdx = -1; uint64_t shownSeq = 0;
    // DONE CHECK (2026-12-24). The game and the headset side use two graphics devices, and nothing orders their work: a slot was offered as soon as the
    // copy into it was ASKED for. When the graphics card ran late the headset got what the slot held before, a picture from ~5 pictures ago, so the
    // world jumped back and forth exactly when the game could not keep up (tools/test_handover.cpp). Now a slot counts only once its copy has finished.
    std::atomic<bool> askDone{true}; std::atomic<uint64_t> unfinished{0};
    int PickSlot() {   // ringMtx held
        const uint64_t tickNo = clock.no;
        uint64_t seen = agedSeq;
        for (int i = 0; i < kRingSlots; i++) {
            const RingSlot& q = ring[i]; if (!q.valid || q.seq <= agedSeq || !Done(q)) continue;   // a pair arrives when the graphics card has finished it
            const uint64_t age = tickNo > q.pose.tick ? tickNo - q.pose.tick : 0; ageN++; ages[age < 1 ? 0 : age > kMaxHold ? kMaxHold : (int)age]++; if (q.seq > seen) seen = q.seq;
        }
        agedSeq = seen;
        if (ageN >= 180) {   // the shortest delay that at most 1 pair in 60 would miss: longer at once, shorter only after a calm while
            int want = 1, ok = ages[0] + ages[1]; while (want < kMaxHold && (ageN - ok) * 60 > ageN) ok += ages[++want];
            if (want > holdNow.load()) { holdNow.store(want); calm = 0; }
            else if (want < holdNow.load()) { if (++calm >= 6) { holdNow.store(holdNow.load() - 1); calm = 0; } } else calm = 0;
            ageN = 0; for (int& a : ages) a = 0;
        }
        const int h = holdWant.load() < 0 ? holdNow.load() : holdWant.load();
        if (ringLatestIdx < 0 || !ring[ringLatestIdx].valid) return -1;
        // `old` = what the pick would be without asking the graphics card; counted whenever that one was not finished yet
        const auto choose = [&](bool ask) { int b = -1; for (int i = 0; i < kRingSlots; i++) if (ring[i].valid && (!ask || Done(ring[i])) && ring[i].pose.tick + h <= tickNo && (b < 0 || ring[i].seq > ring[b].seq)) b = i; return b; };
        const int old = h == 0 ? ringLatestIdx : choose(false); if (old >= 0 && !Done(ring[old])) unfinished.fetch_add(1);
        const bool ask = askDone.load(); int best = ask ? choose(true) : old;
        const bool haveShown = shownIdx >= 0 && ring[shownIdx].valid && ring[shownIdx].seq == shownSeq;
        if (best < 0 || (haveShown && ring[best].seq < shownSeq)) {
            best = haveShown ? shownIdx : ask ? -1 : ringLatestIdx;
            if (best < 0) for (int i = 0; i < kRingSlots; i++) if (ring[i].valid && Done(ring[i]) && (best < 0 || ring[i].seq > ring[best].seq)) best = i;
            if (best < 0) return -1;   // the very first pair is still being drawn
        }
        if (ring[best].seq != shownSeq) (tickNo - ring[best].pose.tick == (uint64_t)h ? onTime : lateShown).fetch_add(1);
        shownIdx = best; shownSeq = ring[best].seq; return best;
    }

    // Stage origin (updated on Recenter once FOCUSED)
    float viewPx = 0.0f, viewPy = 0.0f, viewPz = 0.0f;
    float viewQy = 0.0f, viewQw = 1.0f;
    float eyeTanSpan = 2.0f;
    bool hasRecentered = false;
    MenuPlace menuPlace; std::atomic<bool> menuLook{true};   // the panel opens where the player faces (false = over the game window)

    // Stats
    mutable std::mutex statMtx;
    int xrSessionState = 0;
    bool xrRunning = false;
    float lastPeriodMs = 11.111f;
    int loggedLayerMode = -1;
    uint64_t statXrFrames = 0;
    uint64_t statSubmittedPairs = 0;
    uint64_t statRepeatedPairs = 0, statSkipped = 0, statLongWaits = 0;

    static double NowMs() { static LARGE_INTEGER f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q; }(); LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }
    HANDLE napTimer = nullptr;
    void SleepUntil(double ms) {   // exact to well under a millisecond; plain Sleep can be 15 ms late
        if (!napTimer) napTimer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
        for (double left; (left = ms - NowMs()) > 0.05;) {
            LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(left * 10000.0);
            if (napTimer && SetWaitableTimer(napTimer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(napTimer, 100); else Sleep(1);
        }
    }

    template <typename T>
    bool GetFn(const char* name, T& out) {
        PFN_xrVoidFunction f = nullptr;
        XrResult r = gipa(inst, name, &f);
        if (XR_FAILED(r) || !f) {
            rlog::Write("XR missing %s (%d)", name, (int)r);
            return false;
        }
        out = (T)f;
        return true;
    }

    bool CreateD3D11OnAdapter(LUID luid) {
        IDXGIFactory1* fac = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac))) return false;
        IDXGIAdapter1* chosen = nullptr;
        for (UINT i = 0; ; i++) {
            IDXGIAdapter1* ad = nullptr;
            if (fac->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            ad->GetDesc1(&desc);
            if ((luid.LowPart == 0 && luid.HighPart == 0) ||
                (desc.AdapterLuid.LowPart == luid.LowPart && desc.AdapterLuid.HighPart == luid.HighPart)) {
                chosen = ad;
                rlog::Write("XR D3D11 device on %ls", desc.Description);
                break;
            }
            ad->Release();
        }
        fac->Release();
        D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL outFl{};
        HRESULT hr = D3D11CreateDevice(chosen, chosen ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                       nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       fls, 2, D3D11_SDK_VERSION, &dev, &outFl, &ctx);
        if (chosen) chosen->Release();
        if (FAILED(hr)) {
            rlog::Write("XR D3D11CreateDevice failed hr=0x%08lx", (unsigned long)hr);
            return false;
        }
        return true;
    }

    bool CompileShaders() {
        HMODULE compDll = LoadLibraryA("d3dcompiler_47.dll");
        if (!compDll) { rlog::Write("XR no d3dcompiler_47.dll"); return false; }
        auto compile = (pD3DCompile)GetProcAddress(compDll, "D3DCompile");
        if (!compile) return false;

        auto makePair = [&](const char* src, const char* name, ID3D11VertexShader** vs, ID3D11PixelShader** ps) -> bool {
            ID3DBlob *vb = nullptr, *pb = nullptr, *err = nullptr;
            size_t len = strlen(src);
            if (FAILED(compile(src, len, name, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vb, &err)) ||
                FAILED(compile(src, len, name, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &pb, &err))) {
                rlog::Write("XR shader %s error: %s", name, err ? (const char*)err->GetBufferPointer() : "unknown");
                if (vb) vb->Release();
                if (pb) pb->Release();
                if (err) err->Release();
                return false;
            }
            dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, vs);
            dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, ps);
            vb->Release();
            pb->Release();
            if (err) err->Release();
            return *vs && *ps;
        };

        if (!makePair(kCasShader, "cas", &casVs, &casPs)) return false;
        if (!makePair(kStageShader, "stage", &stageVs, &stagePs)) return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.ByteWidth = 48; // amount, texel x/y, flip + window mapping (sx, ox, sy, oy) + brightness, contrast, colour
        dev->CreateBuffer(&cbd, nullptr, &casCb);
        cbd.ByteWidth = 512; // 4 float4 corners + tint + hud params + source rect
        dev->CreateBuffer(&cbd, nullptr, &stageCb);

        D3D11_SAMPLER_DESC sd{};
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        dev->CreateSamplerState(&sd, &pointSamp);
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        dev->CreateSamplerState(&sd, &linearSamp);

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        dev->CreateRasterizerState(&rd, &noCull);

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &alphaBlend);
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;   // the game's HUD: colour already multiplied by its coverage
        dev->CreateBlendState(&bd, &premulBlend);

        // Create ImGui menu offscreen texture (1440x1080) — TYPELESS so ImGui writes sRGB to UNORM RTV
        // and the Steady projection pass decodes sRGB cleanly via UNORM_SRGB SRV (zero gamma washout!)
        D3D11_TEXTURE2D_DESC md{};
        md.Width = kMenuW; md.Height = kMenuH;
        md.MipLevels = md.ArraySize = 1;
        md.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        md.SampleDesc.Count = 1;
        md.Usage = D3D11_USAGE_DEFAULT;
        md.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(dev->CreateTexture2D(&md, nullptr, &menuTex))) {
            D3D11_RENDER_TARGET_VIEW_DESC mrv{};
            mrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            mrv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            dev->CreateRenderTargetView(menuTex, &mrv, &menuRtv);

            D3D11_SHADER_RESOURCE_VIEW_DESC msv{};
            msv.Format = (swapFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
            msv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            msv.Texture2D.MipLevels = 1;
            dev->CreateShaderResourceView(menuTex, &msv, &menuSrv);
        }
        return true;
    }

    void ReleaseSwap(Swap& sw) {
        for (auto* v : sw.rtvs) if (v) v->Release();
        sw.rtvs.clear();
        sw.images.clear();
        if (sw.handle) { p_destroySwap(sw.handle); sw.handle = XR_NULL_HANDLE; }
    }

    bool CreateSwap(Swap& sw, int w, int h, XrSwapchainUsageFlags usage) {
        ReleaseSwap(sw);
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags = usage;
        ci.format = swapFormat;
        ci.sampleCount = 1;
        ci.width = (uint32_t)w;
        ci.height = (uint32_t)h;
        ci.faceCount = ci.arraySize = ci.mipCount = 1;
        XrResult r = p_createSwap(sess, &ci, &sw.handle);
        if (XR_FAILED(r)) { rlog::Write("XR xrCreateSwapchain(%dx%d) failed: %d", w, h, (int)r); return false; }
        uint32_t cnt = 0;
        p_enumImages(sw.handle, 0, &cnt, nullptr);
        sw.images.assign(cnt, XrSwapchainImageD3D11KHR{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        p_enumImages(sw.handle, cnt, &cnt, (XrSwapchainImageBaseHeader*)sw.images.data());
        sw.rtvs.assign(cnt, nullptr);
        return true;
    }

    void ReleaseRingLocked() {
        for (int s = 0; s < kRingSlots; s++) {
            for (int e = 0; e < 2; e++) {
                if (ring[s].gameTex[e]) { ring[s].gameTex[e]->Release(); ring[s].gameTex[e] = nullptr; }
                if (ring[s].xrSrv[e])   { ring[s].xrSrv[e]->Release();   ring[s].xrSrv[e] = nullptr; }
                if (ring[s].xrTex[e])   { ring[s].xrTex[e]->Release();   ring[s].xrTex[e] = nullptr; }
                ring[s].sharedHandle[e] = nullptr;
            }
            ring[s].valid = false;
            ring[s].seq = 0;
        }
        ringLatestIdx = -1;
        ringWriteIdx = 0;
        openedGameDev = nullptr;
    }

    bool CreateRingAndStageTargets(int w, int h) {
        if (w < 64 || h < 64) return false;
        std::lock_guard<std::mutex> lk(ringMtx);
        ReleaseRingLocked();

        for (int e = 0; e < 2; e++) {
            if (sharpSrv[e]) { sharpSrv[e]->Release(); sharpSrv[e] = nullptr; }
            if (sharpRtv[e]) { sharpRtv[e]->Release(); sharpRtv[e] = nullptr; }
            if (sharpTex[e]) { sharpTex[e]->Release(); sharpTex[e] = nullptr; }
        }

        // Create 4-slot shared texture ring (R8G8B8A8_TYPELESS to match Unity's RenderTexture fmt=27 cleanly)
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

        bool srgb = (swapFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;

        for (int s = 0; s < kRingSlots; s++) {
            for (int e = 0; e < 2; e++) {
                HRESULT hr = dev->CreateTexture2D(&td, nullptr, &ring[s].xrTex[e]);
                if (FAILED(hr)) {
                    rlog::Write("XR failed creating shared ring texture %dx%d hr=0x%08lx", w, h, (unsigned long)hr);
                    return false;
                }
                dev->CreateShaderResourceView(ring[s].xrTex[e], &srvd, &ring[s].xrSrv[e]);
                IDXGIResource* res = nullptr;
                if (SUCCEEDED(ring[s].xrTex[e]->QueryInterface(__uuidof(IDXGIResource), (void**)&res))) {
                    res->GetSharedHandle(&ring[s].sharedHandle[e]);
                    res->Release();
                }
            }
        }

        // Sharpen intermediate targets (UNORM RTV + SRV matching swapFormat sRGB decoding)
        D3D11_TEXTURE2D_DESC st = td;
        st.MiscFlags = 0;
        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC ssrv{};
        ssrv.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        ssrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        ssrv.Texture2D.MipLevels = 1;

        for (int e = 0; e < 2; e++) {
            dev->CreateTexture2D(&st, nullptr, &sharpTex[e]);
            dev->CreateRenderTargetView(sharpTex[e], &rtvd, &sharpRtv[e]);
            dev->CreateShaderResourceView(sharpTex[e], &ssrv, &sharpSrv[e]);
        }

        ringW = w;
        ringH = h;
        rlog::Write("XR shared %d-slot ring ready: %dx%d", kRingSlots, w, h);

        // Recreate quad swapchains for Floating Panel mode
        for (int e = 0; e < 2; e++) {
            CreateSwap(quadSwap[e], w, h, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT);
        }
        return true;
    }

    bool InitOpenXR(int initW, int initH) {
        VrConfig localCfg;
        { std::lock_guard<std::mutex> lk(cfgMtx); localCfg = cfg; }

        if (!localCfg.runtimeJson.empty()) {
            SetEnvironmentVariableA("XR_RUNTIME_JSON", localCfg.runtimeJson.c_str());
            rlog::Write("XR using per-process XR_RUNTIME_JSON=%s", localCfg.runtimeJson.c_str());
        }

        std::string loaderPath = modDir + "\\openxr_loader.dll";
        loader = LoadLibraryA(loaderPath.c_str());
        if (!loader) {
            statusText = "openxr_loader.dll not found";
            rlog::Write("XR failed loading %s (err=%lu)", loaderPath.c_str(), GetLastError());
            return false;
        }
        gipa = (PFN_xrGetInstanceProcAddr)GetProcAddress(loader, "xrGetInstanceProcAddr");
        if (!gipa) return false;

        PFN_xrCreateInstance pCreateInst = nullptr;
        if (XR_FAILED(gipa(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction*)&pCreateInst)) || !pCreateInst) {
            statusText = "No OpenXR runtime active";
            return false;
        }

        const char* exts[] = { XR_KHR_D3D11_ENABLE_EXTENSION_NAME };
        XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
        strcpy_s(ici.applicationInfo.applicationName, "NrtwVR");
        ici.applicationInfo.applicationVersion = 1;
        strcpy_s(ici.applicationInfo.engineName, "Unity 6");
        ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
        ici.enabledExtensionCount = 1;
        ici.enabledExtensionNames = exts;

        XrResult r = pCreateInst(&ici, &inst);
        if (XR_FAILED(r)) {
            statusText = "OpenXR runtime unavailable (start Virtual Desktop or SteamVR)";
            rlog::Write("XR xrCreateInstance failed: %d", (int)r);
            return false;
        }

        PFN_xrGetInstanceProperties pProps = nullptr;
        if (GetFn("xrGetInstanceProperties", pProps)) {
            XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
            if (XR_SUCCEEDED(pProps(inst, &ip))) {
                runtimeName = ip.runtimeName;
                isVirtualDesktop = (runtimeName.find("VirtualDesktop") != std::string::npos || runtimeName.find("VDXR") != std::string::npos);
                isSteamVR = (runtimeName.find("SteamVR") != std::string::npos);
                rlog::Write("XR runtime: %s %u.%u.%u (VD=%d SteamVR=%d)",
                            runtimeName.c_str(),
                            XR_VERSION_MAJOR(ip.runtimeVersion),
                            XR_VERSION_MINOR(ip.runtimeVersion),
                            XR_VERSION_PATCH(ip.runtimeVersion),
                            isVirtualDesktop ? 1 : 0, isSteamVR ? 1 : 0);
            }
        }

        PFN_xrGetSystem pGetSys = nullptr;
        if (!GetFn("xrGetSystem", pGetSys)) return false;
        XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
        sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        r = pGetSys(inst, &sgi, &sys);
        if (XR_FAILED(r)) {
            statusText = "No VR headset detected";
            rlog::Write("XR xrGetSystem failed: %d", (int)r);
            return false;
        }

        PFN_xrGetSystemProperties pSysProps = nullptr;
        if (GetFn("xrGetSystemProperties", pSysProps)) {
            XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
            if (XR_SUCCEEDED(pSysProps(inst, sys, &sp))) {
                systemName = sp.systemName;
                rlog::Write("XR headset: %s", systemName.c_str());
            }
        }

        // Check alpha-blend passthrough support
        PFN_xrEnumerateEnvironmentBlendModes pEnumBlend = nullptr;
        if (GetFn("xrEnumerateEnvironmentBlendModes", pEnumBlend)) {
            uint32_t bc = 0;
            if (XR_SUCCEEDED(pEnumBlend(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &bc, nullptr)) && bc > 0) {
                std::vector<XrEnvironmentBlendMode> modes(bc);
                pEnumBlend(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, bc, &bc, modes.data());
                for (auto m : modes) if (m == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND) supportsAlphaBlend = true;
            }
        }

        PFN_xrGetD3D11GraphicsRequirementsKHR pReq11 = nullptr;
        if (!GetFn("xrGetD3D11GraphicsRequirementsKHR", pReq11)) return false;
        XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
        if (XR_FAILED(pReq11(inst, sys, &req))) return false;

        if (!CreateD3D11OnAdapter(req.adapterLuid)) return false;
        if (!CompileShaders()) return false;

        PFN_xrCreateSession pCreateSess = nullptr;
        if (!GetFn("xrCreateSession", pCreateSess)) return false;
        XrGraphicsBindingD3D11KHR bind{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        bind.device = dev;
        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
        sci.next = &bind;
        sci.systemId = sys;
        r = pCreateSess(inst, &sci, &sess);
        if (XR_FAILED(r)) {
            statusText = "OpenXR session refused";
            rlog::Write("XR xrCreateSession failed: %d", (int)r);
            return false;
        }

        // SteamVR LOCAL space can roll 180 deg after 3 s (VR_ESSENTIALS §11 SVRSPACE) -> use STAGE on SteamVR!
        PFN_xrCreateReferenceSpace pCreateSpace = nullptr;
        if (!GetFn("xrCreateReferenceSpace", pCreateSpace)) return false;
        XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        rsci.referenceSpaceType = isSteamVR ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
        rsci.poseInReferenceSpace.orientation.w = 1.0f;
        r = pCreateSpace(sess, &rsci, &space);
        if (XR_FAILED(r) && isSteamVR) {
            rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            r = pCreateSpace(sess, &rsci, &space);
        }
        if (XR_FAILED(r)) return false;

        // Choose RGBA8_UNORM_SRGB (or RGBA8_UNORM)
        PFN_xrEnumerateSwapchainFormats pEnumFmt = nullptr;
        if (GetFn("xrEnumerateSwapchainFormats", pEnumFmt)) {
            uint32_t fc = 0;
            pEnumFmt(sess, 0, &fc, nullptr);
            std::vector<int64_t> fmts(fc);
            pEnumFmt(sess, fc, &fc, fmts.data());
            int64_t chosen = 0;
            for (auto f : fmts) if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) chosen = f;
            if (!chosen) for (auto f : fmts) if (f == DXGI_FORMAT_R8G8B8A8_UNORM) chosen = f;
            if (chosen) swapFormat = chosen;
        }

        // Recommended near-square eye size
        PFN_xrEnumerateViewConfigurationViews pEnumViews = nullptr;
        if (GetFn("xrEnumerateViewConfigurationViews", pEnumViews)) {
            XrViewConfigurationView v[2] = {
                XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW},
                XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW}
            };
            uint32_t vc = 0;
            if (XR_SUCCEEDED(pEnumViews(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &vc, v)) && vc >= 2) {
                recW = (int)v[0].recommendedImageRectWidth;
                recH = (int)v[0].recommendedImageRectHeight;
                rlog::Write("XR headset recommends %dx%d per eye (swapFormat=%lld, alphaBlend=%d)",
                            recW, recH, (long long)swapFormat, supportsAlphaBlend ? 1 : 0);
            }
        }

        if (!GetFn("xrPollEvent", p_poll) || !GetFn("xrBeginSession", p_beginSession) ||
            !GetFn("xrEndSession", p_endSession) || !GetFn("xrWaitFrame", p_waitFrame) ||
            !GetFn("xrBeginFrame", p_beginFrame) || !GetFn("xrEndFrame", p_endFrame) ||
            !GetFn("xrLocateViews", p_locate) || !GetFn("xrCreateSwapchain", p_createSwap) ||
            !GetFn("xrDestroySwapchain", p_destroySwap) || !GetFn("xrEnumerateSwapchainImages", p_enumImages) ||
            !GetFn("xrAcquireSwapchainImage", p_acquire) || !GetFn("xrWaitSwapchainImage", p_waitImage) ||
            !GetFn("xrReleaseSwapchainImage", p_release) || !GetFn("xrDestroyInstance", p_destroyInst)) {
            return false;
        }

        // Create full-view eye projection swapchains (Steady mode) + menu quad swapchain
        if (recW > 0 && recH > 0) {
            for (int e = 0; e < 2; e++) {
                CreateSwap(projSwap[e], recW, recH, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
            }
        }
        CreateSwap(menuSwap, kMenuW, kMenuH, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT);

        if (!CreateRingAndStageTargets(initW, initH)) return false;

        statusText = "VR Active";
        return true;
    }

    int EffectiveLayerMode(const VrConfig& c, bool viewsValid) const {
        if (recW <= 0 || !viewsValid) return 0;
        if (c.pictureMode == 1) return 1; // Steady
        if (c.pictureMode == 2) return 0; // Floating panel
        // Auto: Steady on Virtual Desktop, Floating Panel on SteamVR/others (actually Steady looks great everywhere!)
        return isVirtualDesktop ? 1 : 1; // Default Steady everywhere (rock-solid & supports menu + surround cleanly!)
    }

    void RunSharpen(int e, ID3D11ShaderResourceView* srcSrv, float amount, int flip = 0, const float* xf = nullptr, const VrConfig* look = nullptr) {
        if (!sharpRtv[e] || !casVs || !casPs) return;
        float params[12] = { amount, 1.0f / (float)ringW, 1.0f / (float)ringH, (float)flip, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f };
        if (look) { params[8] = look->brightness; params[9] = look->contrast; params[10] = look->colour; }
        if (xf) memcpy(&params[4], xf, 16);
        ctx->UpdateSubresource(casCb, 0, nullptr, params, 0, 0);
        D3D11_VIEWPORT vp{0, 0, (float)ringW, (float)ringH, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(noCull);
        ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, &sharpRtv[e], nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(casVs, nullptr, 0);
        ctx->PSSetShader(casPs, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &casCb);
        ctx->PSSetSamplers(0, 1, &linearSamp);   // the window mapping lands between pixels
        ctx->PSSetShaderResources(0, 1, &srcSrv);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* noSrv = nullptr;
        ID3D11RenderTargetView* noRtv = nullptr;
        ctx->PSSetShaderResources(0, 1, &noSrv);
        ctx->OMSetRenderTargets(1, &noRtv, nullptr);
    }

    void DrawQuadInEye(ID3D11RenderTargetView* rtv, ID3D11ShaderResourceView* srv,
                       const float corners[16], bool useAlphaBlend, bool keyBlack = false, float hudScale = 0.0f, const float* srcRect = nullptr, bool premul = false, const float* cells = nullptr) {
        float cbData[128] = {};
        if (cells) memcpy(&cbData[28], cells, 100 * sizeof(float));
        memcpy(cbData, corners, 64);
        cbData[20] = hudScale;
        if (srcRect) { cbData[21] = 1.0f; memcpy(&cbData[24], srcRect, 16); }
        cbData[16] = 1.0f; cbData[17] = 1.0f; cbData[18] = 1.0f;
        cbData[19] = keyBlack ? 2.0f : (useAlphaBlend ? 1.0f : 0.0f);
        ctx->UpdateSubresource(stageCb, 0, nullptr, cbData, 0, 0);

        D3D11_VIEWPORT vp{0, 0, (float)recW, (float)recH, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(noCull);
        ctx->OMSetBlendState(premul ? premulBlend : useAlphaBlend ? alphaBlend : nullptr, nullptr, 0xffffffff);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(stageVs, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &stageCb);
        ctx->PSSetShader(stagePs, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &stageCb);
        ctx->PSSetSamplers(0, 1, &linearSamp);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(4, 0);

        ID3D11ShaderResourceView* noSrv = nullptr;
        ID3D11RenderTargetView* noRtv = nullptr;
        ctx->PSSetShaderResources(0, 1, &noSrv);
        ctx->OMSetRenderTargets(1, &noRtv, nullptr);
    }

    // World-attached HUD pieces, each at the depth of the thing it belongs to. A piece sits on the sheet where the game's own (middle) camera
    // sees its object. For an eye moved by (ex, ey) and back by ez the same point, at depth z, lands on the glass (depth g) at
    //   stage = ((s * z - e) / (z + ez) * (g + ez) + e) / g        with s = sheet place, e = eye offset x lens (both in -1..1 units)
    // which is exactly where the world picture shows the object: a stretch and a shift of the sheet, nothing is cut out or redrawn.
    // fp = the stage now, null = draw straight into the stage picture (Floating mode).
    void DrawWorldHud(ID3D11RenderTargetView* rtv, int e, const XrFramePose& pic, const XrFramePose* fp, const XrPosef* eyePose, const XrFovf* fov, const VrConfig& c, const HudSet& u) {
        for (int sheet = 1; sheet < kSheets; sheet++) {
            if (!u.has[sheet] || !u.srv[sheet]) continue;
            const bool deep = c.hudWorld != 0;
            float z[XrFramePose::kAnchors], cells[100] = {}; int n = 0; const float aspect = hudH > 0 ? (float)hudW / (float)hudH : 1.7778f;
            const float g = pic.glass > 0.01f ? pic.glass : 1.0f;
            for (int i = 0; i < pic.anchors && deep; i++) {
                const auto& a = pic.anchor[i]; if (a.sheet != sheet) continue;
                cells[4 + n * 4] = a.u * aspect; cells[5 + n * 4] = 1.0f - a.v;   // the sheet is stored upside down
                z[n++] = a.z > 0.0f ? fmaxf(a.z * (1.0f - c.hudPull), g * 0.4f) : g;
            }
            const bool atGlass = n == 0; if (atGlass) { n = 1; z[0] = g; }
            for (int i = 0; i < n; i++) {
                float box[4]; CellBox(cells + 4, n, i, aspect, box);
                if (box[2] <= box[0] || box[3] <= box[1]) continue;
                cells[0] = (float)n; cells[1] = (float)i; cells[2] = aspect;
                const float ez = fmaxf(pic.eyeOff[e][2], -0.75f * g), k = z[i] / (z[i] + ez) * (g + ez) / g;
                const float ox = pic.eyeOff[e][0] * (1.0f - (g + ez) / (z[i] + ez)) / g, oy = pic.eyeOff[e][1] * (1.0f - (g + ez) / (z[i] + ez)) / g;
                const float x0 = (2 * box[0] - 1) * k + ox, x1 = (2 * box[2] - 1) * k + ox, y0 = (2 * box[1] - 1) * k + oy, y1 = (2 * box[3] - 1) * k + oy;
                float q[16];
                if (fp) {
                    const float cx = 0.25f * (x0 + x1) * fp->stageW, cy = 0.25f * (y0 + y1) * fp->stageH;
                    const V3 off = RotateQ({ 0.0f, fp->stageQy, 0.0f, fp->stageQw }, { cx, cy, 0.0f });
                    float hc[16];
                    ProjectRectCorners(fp->stageCx + off.x, fp->stageCy + off.y, fp->stageCz + off.z, 0.5f * (x1 - x0) * fp->stageW, 0.5f * (y1 - y0) * fp->stageH, fp->stageQy, fp->stageQw, *eyePose, *fov, hc);
                    memcpy(q, hc + 8, 32); memcpy(q + 8, hc, 32);
                } else { const float t[16] = { x0, y0, 0, 1, x1, y0, 0, 1, x0, y1, 0, 1, x1, y1, 0, 1 }; memcpy(q, t, 64); }
                const float src[4] = { box[0], box[1], box[2] - box[0], box[3] - box[1] };
                DrawQuadInEye(rtv, u.srv[sheet], q, true, false, 0.0f, src, true, cells);
            }
        }
    }
    // the part of the sheet that is nearest to anchor `me`, as a box in 0..1 (the shader cuts the exact shape)
    static void CellBox(const float* a, int n, int me, float aspect, float out[4]) {
        float px[64] = { 0, aspect, aspect, 0 }, py[64] = { 0, 0, 1, 1 }; int m = 4;
        for (int i = 0; i < n && m; i++) {
            const float nx = a[i * 4] - a[me * 4], ny = a[i * 4 + 1] - a[me * 4 + 1]; if (i == me || (nx == 0 && ny == 0)) continue;
            const float d = 0.5f * (nx * (a[i * 4] + a[me * 4]) + ny * (a[i * 4 + 1] + a[me * 4 + 1]));
            float qx[64], qy[64]; int k = 0;
            for (int j = 0; j < m && k < 62; j++) {
                const int j2 = (j + 1) % m; const float s0 = nx * px[j] + ny * py[j] - d, s1 = nx * px[j2] + ny * py[j2] - d;
                if (s0 <= 0) { qx[k] = px[j]; qy[k++] = py[j]; }
                if ((s0 < 0 && s1 > 0) || (s0 > 0 && s1 < 0)) { const float t = s0 / (s0 - s1); qx[k] = px[j] + (px[j2] - px[j]) * t; qy[k++] = py[j] + (py[j2] - py[j]) * t; }
            }
            m = k; memcpy(px, qx, sizeof(float) * m); memcpy(py, qy, sizeof(float) * m);
        }
        float lx = 9, ly = 9, hx = -9, hy = -9; for (int j = 0; j < m; j++) { lx = fminf(lx, px[j]); hx = fmaxf(hx, px[j]); ly = fminf(ly, py[j]); hy = fmaxf(hy, py[j]); }
        out[0] = lx / aspect; out[1] = ly; out[2] = hx / aspect; out[3] = hy;
    }

    void ComputeStagePose(const VrConfig& c, XrFramePose& p) const {
        float aspect = (ringW > 0 && ringH > 0) ? ((float)ringW / (float)ringH) : (2560.0f / 1080.0f);
        float w = c.stageWidth;
        float h = w / aspect;
        XrQuaternionf q{0.0f, viewQy, 0.0f, viewQw};
        V3 fwd = RotateQ(q, {0.0f, 0.0f, -c.stageDistance});
        p.stageCx = viewPx + fwd.x;
        p.stageCy = viewPy + fwd.y + c.stageHeight;   // like hanging a screen higher: the picture itself does not change
        p.stageCz = viewPz + fwd.z;
        p.stageW = w;
        p.stageH = h;
        p.stageQy = viewQy;
        p.stageQw = viewQw;
        p.viewPx = viewPx;
        p.viewPy = viewPy;
        p.viewPz = viewPz;
        p.viewQy = viewQy;
        p.viewQw = viewQw;
    }

    void RecenterFromViews(const XrView views[2]) {
        viewPx = 0.5f * (views[0].pose.position.x + views[1].pose.position.x);
        viewPy = 0.5f * (views[0].pose.position.y + views[1].pose.position.y);
        viewPz = 0.5f * (views[0].pose.position.z + views[1].pose.position.z);
        V3 fwd = RotateQ(views[0].pose.orientation, {0.0f, 0.0f, -1.0f});
        float yaw = atan2f(-fwd.x, -fwd.z);
        viewQy = sinf(yaw * 0.5f);
        viewQw = cosf(yaw * 0.5f);
        eyeTanSpan = tanf(views[0].fov.angleRight) - tanf(views[0].fov.angleLeft);
        hasRecentered = true; menuPlace.set = false;   // an open panel comes along
        rlog::Write("RECENTER view (%.3f, %.3f, %.3f) yaw %.1f deg, eyeSpan %.3f",
                    viewPx, viewPy, viewPz, yaw * 57.2957795f, eyeTanSpan);
    }

    void WorkerLoop(int initW, int initH) {
        if (!InitOpenXR(initW, initH)) {
            state.store(3);
            return;
        }
        state.store(2);
        rlog::Write("XR OpenXR worker loop started");

        uint64_t lastSubmittedSeq = 0, said[5] = {};
        double lastNewMs = 0, saidMs = 0, longestWait = 0;

        while (!stopFlag.load()) {
            // Check deferred ring resize (e.g. 2560x1440 splash -> 2560x1080 gameplay)
            if (wantResizeRing.exchange(false)) {
                int nw = pendingStageW.load(), nh = pendingStageH.load();
                if (nw > 64 && nh > 64 && (nw != ringW || nh != ringH)) {
                    CreateRingAndStageTargets(nw, nh);
                }
            }

            if (wantHudResize.exchange(false)) {
                int nw = hudPendW.load(), nh = hudPendH.load(), n0w = hudPend0W.load(), n0h = hudPend0H.load();
                if (nw > 16 && nh > 16 && (nw != hudW || nh != hudH || n0w != hud0W || n0h != hud0H)) CreateHudTexture(nw, nh, n0w, n0h);
            }

            // Poll OpenXR events
            XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
            while (p_poll(inst, &ev) == XR_SUCCESS) {
                if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                    auto* s = (XrEventDataSessionStateChanged*)&ev;
                    xrSessionState = (int)s->state;
                    rlog::Write("XR session state %d", xrSessionState);
                    if (s->state == XR_SESSION_STATE_READY) {
                        XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                        bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        XrResult r = p_beginSession(sess, &bi);
                        rlog::Write("XR xrBeginSession: %d", (int)r);
                        if (XR_SUCCEEDED(r)) xrRunning = true;
                    } else if (s->state == XR_SESSION_STATE_STOPPING) {
                        xrRunning = false;
                        p_endSession(sess);
                    } else if (s->state == XR_SESSION_STATE_EXITING || s->state == XR_SESSION_STATE_LOSS_PENDING) {
                        xrRunning = false;
                        stopFlag.store(true);
                    }
                } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                    rlog::Write("XR runtime recentred -> recentring stage");
                    wantRecenter.store(true);
                }
                ev = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
            }

            if (!xrRunning) {
                Sleep(10);
                continue;
            }

            // 1. Wait for runtime frame tick (paces the whole system!)
            XrFrameState fs{XR_TYPE_FRAME_STATE};
            const double waitFrom = NowMs();
            XrResult wr = p_waitFrame(sess, nullptr, &fs);
            if (XR_FAILED(wr)) { Sleep(5); continue; }

            const double waitedMs = NowMs() - waitFrom;
            // SteamVR waitFrame can report multiples when behind (VR_ESSENTIALS §11 SVRPACE)
            if (const float p = clock.Period((float)(fs.predictedDisplayPeriod / 1e6)); p > 0 && p < 25.0f) lastPeriodMs = p;
            clock.Real(fs.predictedDisplayTime, lastPeriodMs / 1000.0, NowMs());
            if (waitedMs > lastPeriodMs * 1.6) statLongWaits++;
            if (waitedMs > longestWait) longestWait = waitedMs;

            VrConfig localCfg;
            { std::lock_guard<std::mutex> lk(cfgMtx); localCfg = cfg; }
            XrView views[2] = { XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW} };
            bool viewsValid = false;
            XrFramePose fp{};
            const auto publish = [&] {   // head pose for this tick -> game thread
                viewsValid = false;
                if (fs.shouldRender) {
                    XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
                    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    li.displayTime = clock.shownNs;
                    li.space = space;
                    XrViewState vs{XR_TYPE_VIEW_STATE};
                    uint32_t vc = 0;
                    if (XR_SUCCEEDED(p_locate(sess, &li, &vs, 2, &vc, views)) && vc == 2) {
                        bool posOk = (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
                        bool oriOk = (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0;
                        viewsValid = posOk && oriOk;
                        // Auto-recenter ONLY once session is FOCUSED (5) so VD's pre-focus stand-in pose is ignored!
                        if (viewsValid && wantRecenter.load() && xrSessionState == XR_SESSION_STATE_FOCUSED) {
                            wantRecenter.store(false);
                            RecenterFromViews(views);
                        }
                    }
                }
                fp = XrFramePose{};
                fp.running = true;
                fp.shouldRender = fs.shouldRender != 0;
                fp.viewsValid = viewsValid;
                fp.sessionState = xrSessionState;
                fp.periodMs = lastPeriodMs; fp.tick = clock.no; fp.tickSec = clock.sec;
                for (int e = 0; e < 2; e++) {
                    fp.eye[e] = {
                        views[e].pose.position.x, views[e].pose.position.y, views[e].pose.position.z,
                        views[e].pose.orientation.x, views[e].pose.orientation.y, views[e].pose.orientation.z, views[e].pose.orientation.w,
                        views[e].fov.angleLeft, views[e].fov.angleRight, views[e].fov.angleUp, views[e].fov.angleDown
                    };
                }
                ComputeStagePose(localCfg, fp);
                {
                    std::lock_guard<std::mutex> lk(poseMtx);
                    fp.frameSeq = ++latestFrameSeq;
                    latestPose = fp;
                }
                frameReadyCv.notify_one();
            };
            publish();

            // Which picture is due now? With repeats off, a refresh without a new one sends nothing: Virtual Desktop then counts only real pictures.
            // After a quarter of a second without any (loading) the last one is sent again, so the headset never believes the game has died.
            int pick = -1; uint64_t pickSeq = 0;
            const auto choose = [&] { std::lock_guard<std::mutex> lk(ringMtx); pick = PickSlot(); pickSeq = pick >= 0 ? ring[pick].seq : 0; };
            choose();
            if (pickSeq != lastSubmittedSeq) lastNewMs = NowMs();
            while (!localCfg.repeatPictures && fs.shouldRender && pick >= 0 && pickSeq == lastSubmittedSeq && NowMs() - lastNewMs < 250.0 && !stopFlag.load() && !wantResizeRing.load()) {
                SleepUntil(clock.NextMs()); clock.Skip(); statSkipped++;
                publish(); choose();
                if (pickSeq != lastSubmittedSeq) lastNewMs = NowMs();
            }
            if (const double now = NowMs(); now - saidMs > 5000) {
                if (saidMs > 0) rlog::Write("SENT to the headset %.1f/s (new %.1f, repeated %.1f, refreshes counted by the clock %.1f) repeat %s | longest wait for the headset %.1f ms, over 1.6 refreshes %llu times | refresh %.2f ms",
                    (statXrFrames - said[0]) * 1000.0 / (now - saidMs), (statSubmittedPairs - said[1]) * 1000.0 / (now - saidMs), (statRepeatedPairs - said[2]) * 1000.0 / (now - saidMs), (statSkipped - said[3]) * 1000.0 / (now - saidMs),
                    localCfg.repeatPictures ? "ON" : "off", longestWait, (unsigned long long)(statLongWaits - said[4]), clock.sec * 1000);
                said[0] = statXrFrames; said[1] = statSubmittedPairs; said[2] = statRepeatedPairs; said[3] = statSkipped; said[4] = statLongWaits; saidMs = now; longestWait = 0;
            }

            // Render ImGui menu texture if open
            bool menuVisible = false;
            if (menuDrawFn && menuRtv) {
                const float clearZero[4] = {0, 0, 0, 0};
                ctx->ClearRenderTargetView(menuRtv, clearZero);
                ctx->OMSetRenderTargets(1, &menuRtv, nullptr);
                D3D11_VIEWPORT mvp{0, 0, (float)kMenuW, (float)kMenuH, 0, 1};
                ctx->RSSetViewports(1, &mvp);
                menuDrawFn(dev, ctx, kMenuW, kMenuH, menuVisible);
                if (!menuVisible) menuPlace.set = false;
                else if (!menuPlace.set) {
                    const auto& o = views[0].pose.orientation;
                    if (menuLook.load() && viewsValid) menuPlace.At(0.5f * (views[0].pose.position.x + views[1].pose.position.x), 0.5f * (views[0].pose.position.z + views[1].pose.position.z), o.x, o.y, o.z, o.w);
                    else { menuPlace.x = viewPx; menuPlace.z = viewPz; menuPlace.qy = viewQy; menuPlace.qw = viewQw; menuPlace.set = !menuLook.load(); }
                    rlog::Write("PANEL opened %.0f deg from the game window, height %.2f m", (atan2f(menuPlace.qy, menuPlace.qw) - atan2f(viewQy, viewQw)) * 2 * 57.29578f, viewPy + localCfg.stageHeight + localCfg.menuHeight);
                }
                ID3D11RenderTargetView* noRtv = nullptr;
                ctx->OMSetRenderTargets(1, &noRtv, nullptr);
            }

            // 2. Begin XR frame & submit latest valid stereo pair from the shared ring (never submit 0 layers!)
            if (XR_FAILED(p_beginFrame(sess, nullptr))) continue;

            int layerMode = EffectiveLayerMode(localCfg, viewsValid);
            if (layerMode != loggedLayerMode && fs.shouldRender) {
                loggedLayerMode = layerMode;
                rlog::Write("XR LAYER mode=%s (%dx%d eyes, stage %dx%d)",
                            layerMode ? "Steady (projection)" : "Floating Panel (quads)",
                            recW, recH, ringW, ringH);
            }

            // Snapshot latest valid ring slot
            int slotIdx = -1;
            XrFramePose slotPose{};
            uint64_t slotSeq = 0;
            {
                std::lock_guard<std::mutex> lk(ringMtx);
                if (pick >= 0) {
                    slotIdx = pick;
                    slotPose = ring[slotIdx].pose;
                    slotSeq = ring[slotIdx].seq;
                }
            }

            XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            XrCompositionLayerProjectionView projViews[2]{};
            XrCompositionLayerQuad quadLayers[3]{};
            const XrCompositionLayerBaseHeader* layers[3]{};
            uint32_t layerCount = 0;

            bool useAlphaEnv = (localCfg.surround == 2 && supportsAlphaBlend);

            if (fs.shouldRender && slotIdx >= 0) {
                if (slotSeq != lastSubmittedSeq) {
                    lastSubmittedSeq = slotSeq;
                    statSubmittedPairs++;
                } else {
                    statRepeatedPairs++;
                }

                // Use the exact pose that rendered this eye pair if views were valid when rendered,
                // else fall back to current located views (e.g. during loading repeats).
                XrPosef usePose[2];
                XrFovf useFov[2];
                bool posesOk = true;
                for (int e = 0; e < 2; e++) {
                    const auto& ep = slotPose.viewsValid ? slotPose.eye[e] : fp.eye[e];
                    float qlen = ep.qx * ep.qx + ep.qy * ep.qy + ep.qz * ep.qz + ep.qw * ep.qw;
                    if (qlen < 0.5f) { posesOk = false; break; }
                    usePose[e] = {{ep.qx, ep.qy, ep.qz, ep.qw}, {ep.px, ep.py, ep.pz}};
                    useFov[e] = {ep.left, ep.right, ep.up, ep.down};
                }
                if (!posesOk) {
                    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
                    fei.displayTime = clock.shownNs;
                    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                    fei.layerCount = 0;
                    p_endFrame(sess, &fei);
                    statXrFrames++;
                    continue;
                }

                // Optional sharpen pass
                bool doSharp = (localCfg.sharpen > 0.01f);
                ID3D11ShaderResourceView* eyeSrvs[2] = {};
                {
                    std::lock_guard<std::mutex> lk(ringMtx);
                    for (int e = 0; e < 2; e++) {
                        if (doSharp) {
                            RunSharpen(e, ring[slotIdx].xrSrv[e], localCfg.sharpen, localCfg.flipPicture, ring[slotIdx].pose.uvx[e], &localCfg);
                            eyeSrvs[e] = sharpSrv[e];
                        } else {
                            // If not sharpening and sRGB swapchain, sharpen pass with amount=0 gives clean sRGB SRV
                            RunSharpen(e, ring[slotIdx].xrSrv[e], 0.0f, localCfg.flipPicture, ring[slotIdx].pose.uvx[e], &localCfg);
                            eyeSrvs[e] = sharpSrv[e];
                        }
                    }
                }

                // Optional one-shot dump of XR eye images
                if (wantDump.exchange(false)) {
                    std::string bp;
                    { std::lock_guard<std::mutex> lk(dumpMtx); bp = dumpBasePath; }
                    SaveTexBmp(dev, ctx, sharpTex[0], bp + "_xr0.bmp");
                    SaveTexBmp(dev, ctx, sharpTex[1], bp + "_xr1.bmp");
                    rlog::Write("XRSHOT saved %s_xr0/1.bmp", bp.c_str());
                }

                if (layerMode == 1 && projSwap[0].handle && projSwap[1].handle) {
                    bool okBoth = true;
                    // Menu world pose (placed slightly in front of the stage, centred on viewer)
                    float mCx, mCz; menuPlace.Centre(localCfg.menuDistance, mCx, mCz);
                    const float mCy = viewPy + localCfg.stageHeight + localCfg.menuHeight;
                    float mW = 1.18f * localCfg.menuSize;
                    float mH = mW * ((float)kMenuH / (float)kMenuW);

                    for (int e = 0; e < 2; e++) {
                        uint32_t idx = 0;
                        if (XR_FAILED(p_acquire(projSwap[e].handle, nullptr, &idx))) { okBoth = false; break; }
                        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                        wi.timeout = 100000000;
                        if (XR_FAILED(p_waitImage(projSwap[e].handle, &wi))) { p_release(projSwap[e].handle, nullptr); okBoth = false; break; }

                        ID3D11RenderTargetView*& rtv = projSwap[e].rtvs[idx];
                        if (!rtv) {
                            D3D11_RENDER_TARGET_VIEW_DESC rv{};
                            rv.Format = (swapFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
                            rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
                            HRESULT hr = dev->CreateRenderTargetView(projSwap[e].images[idx].texture, &rv, &rtv);
                            if (FAILED(hr)) rlog::Write("XR projSwap[%d] RTV failed hr=0x%08lx", e, (unsigned long)hr);
                        }
                        if (rtv) {
                            float bg[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                            if (localCfg.surround == 1) { bg[0] = 0.0f; bg[1] = 1.0f; bg[2] = 0.0f; bg[3] = 1.0f; } // Chroma-Key Green
                            else if (useAlphaEnv)       { bg[0] = 0.0f; bg[1] = 0.0f; bg[2] = 0.0f; bg[3] = 0.0f; } // Transparent
                            ctx->ClearRenderTargetView(rtv, bg);

                            float corners[16];
                            ProjectRectCorners(fp.stageCx, fp.stageCy, fp.stageCz, fp.stageW, fp.stageH, fp.stageQy, fp.stageQw,
                                               usePose[e], useFov[e], corners);
                            DrawQuadInEye(rtv, eyeSrvs[e], corners, false);

                            // Game HUD as its own panel just in front of the stage, moving with it (VR_HUD_GUIDE: never baked into the eyes)
                            if (localCfg.hudMode != 0 && GetTickCount() - hudLastTick.load() < 120) {
                                std::lock_guard<std::mutex> hl(hudMtx);
                                const HudSet& hs = hud[hudOf[slotIdx]];
                                if (hs.srv[0] && hudW > 0 && hs.useW > 0) {
                                    DrawWorldHud(rtv, e, slotPose, &fp, &usePose[e], &useFov[e], localCfg, hs);
                                    const float nx = 2.0f * fp.stageQy * fp.stageQw, nz = 1.0f - 2.0f * fp.stageQy * fp.stageQy; // stage normal toward the viewer
                                    const float hw = fp.stageW, hh = hw * (float)hs.useH / (float)hs.useW;   // the HUD covers the whole window
                                    const float fwd = hs.page ? 0.0f : localCfg.hudForward, up = hs.page ? 0.0f : localCfg.hudHeight; float part[4]; UsedPart(hs, part);   // a menu page lies exactly on the window
                                    // The whole sheet, uncut: the game itself lays its HUD out smaller (HUD size = its own canvas scale, main.cpp HUDSIZE)
                                    float hc[16], fl[16];
                                    ProjectRectCorners(fp.stageCx + nx * fwd, fp.stageCy + up, fp.stageCz + nz * fwd,
                                                       hw, hh, fp.stageQy, fp.stageQw, usePose[e], useFov[e], hc);
                                    memcpy(fl, hc + 8, 32); memcpy(fl + 8, hc, 32);   // Unity render textures are upside down
                                    DrawQuadInEye(rtv, hs.srv[0], fl, true, false, 0.0f, part, true);
                                }
                            }

                            if (menuVisible && menuSrv) {
                                float mCorners[16];
                                ProjectRectCorners(mCx, mCy, mCz, mW, mH, menuPlace.qy, menuPlace.qw,
                                                   usePose[e], useFov[e], mCorners);
                                // Render menu 100% opaque over Chroma-Key Green so zero green fringe bleeds into panel edges
                                DrawQuadInEye(rtv, menuSrv, mCorners, localCfg.surround != 1);
                            }
                        }
                        p_release(projSwap[e].handle, nullptr);

                        projViews[e] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
                        projViews[e].pose = usePose[e];
                        projViews[e].fov = useFov[e];
                        projViews[e].subImage.swapchain = projSwap[e].handle;
                        projViews[e].subImage.imageRect.extent = { recW, recH };
                    }
                    if (okBoth) {
                        projLayer.space = space;
                        projLayer.layerFlags = useAlphaEnv ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
                        projLayer.viewCount = 2;
                        projLayer.views = projViews;
                        layers[layerCount++] = (XrCompositionLayerBaseHeader*)&projLayer;
                    }
                } else if (quadSwap[0].handle && quadSwap[1].handle) {
                    bool okBoth = true;
                    for (int e = 0; e < 2; e++) {
                        uint32_t idx = 0;
                        if (XR_FAILED(p_acquire(quadSwap[e].handle, nullptr, &idx))) { okBoth = false; break; }
                        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                        wi.timeout = 100000000;
                        if (XR_FAILED(p_waitImage(quadSwap[e].handle, &wi))) { p_release(quadSwap[e].handle, nullptr); okBoth = false; break; }
                        if (localCfg.hudMode != 0 && sharpRtv[e] && GetTickCount() - hudLastTick.load() < 120) {   // the HUD at the glass, drawn onto the stage picture
                            std::lock_guard<std::mutex> hl(hudMtx);
                            static const float full[16] = { -1, -1, 0, 1,  1, -1, 0, 1,  -1, 1, 0, 1,  1, 1, 0, 1 };
                            const HudSet& hs = hud[hudOf[slotIdx]];
                            if (hs.srv[0] && hs.useW > 0) { float part[4]; UsedPart(hs, part); const int kw = recW, kh = recH; recW = ringW; recH = ringH; DrawWorldHud(sharpRtv[e], e, slotPose, nullptr, nullptr, nullptr, localCfg, hs); DrawQuadInEye(sharpRtv[e], hs.srv[0], full, true, false, 0.0f, part, true); recW = kw; recH = kh; }
                        }
                        ctx->CopySubresourceRegion(quadSwap[e].images[idx].texture, 0, 0, 0, 0, sharpTex[e], 0, nullptr);
                        p_release(quadSwap[e].handle, nullptr);

                        quadLayers[e] = XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
                        quadLayers[e].space = space;
                        quadLayers[e].eyeVisibility = (e == 0) ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT;
                        quadLayers[e].subImage.swapchain = quadSwap[e].handle;
                        quadLayers[e].subImage.imageRect.extent = { ringW, ringH };
                        quadLayers[e].pose.position = { fp.stageCx, fp.stageCy, fp.stageCz };
                        quadLayers[e].pose.orientation = { 0.0f, fp.stageQy, 0.0f, fp.stageQw };
                        quadLayers[e].size = { fp.stageW, fp.stageH };
                    }
                    if (okBoth) {
                        layers[layerCount++] = (XrCompositionLayerBaseHeader*)&quadLayers[0];
                        layers[layerCount++] = (XrCompositionLayerBaseHeader*)&quadLayers[1];
                    }
                    if (menuVisible && menuSwap.handle && menuTex) {
                        uint32_t midx = 0;
                        if (XR_SUCCEEDED(p_acquire(menuSwap.handle, nullptr, &midx))) {
                            XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                            wi.timeout = 100000000;
                            if (XR_SUCCEEDED(p_waitImage(menuSwap.handle, &wi))) {
                                ctx->CopySubresourceRegion(menuSwap.images[midx].texture, 0, 0, 0, 0, menuTex, 0, nullptr);
                                p_release(menuSwap.handle, nullptr);
                                XrQuaternionf mq{0.0f, menuPlace.qy, 0.0f, menuPlace.qw}; float mCx, mCz; menuPlace.Centre(localCfg.menuDistance, mCx, mCz);
                                quadLayers[2] = XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
                                quadLayers[2].space = space;
                                quadLayers[2].layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                                quadLayers[2].eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                                quadLayers[2].subImage.swapchain = menuSwap.handle;
                                quadLayers[2].subImage.imageRect.extent = { kMenuW, kMenuH };
                                quadLayers[2].pose.position = { mCx, viewPy + localCfg.stageHeight + localCfg.menuHeight, mCz };
                                quadLayers[2].pose.orientation = mq;
                                float mW = 1.05f * localCfg.menuSize;
                                quadLayers[2].size = { mW, mW * ((float)kMenuH / (float)kMenuW) };
                                layers[layerCount++] = (XrCompositionLayerBaseHeader*)&quadLayers[2];
                            } else {
                                p_release(menuSwap.handle, nullptr);
                            }
                        }
                    }
                }
            }

            XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
            fei.displayTime = clock.shownNs;
            fei.environmentBlendMode = useAlphaEnv ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            fei.layerCount = layerCount;
            fei.layers = layers;
            XrResult er = p_endFrame(sess, &fei);
            if (XR_FAILED(er)) {
                static int errLogs = 0;
                if (errLogs++ < 10) rlog::Write("XR xrEndFrame failed: %d (layers=%u)", (int)er, layerCount);
            }
            statXrFrames++;
        }

        // Shutdown OpenXR & D3D11 cleanly
        {
            std::lock_guard<std::mutex> lk(ringMtx);
            ReleaseRingLocked();
        }
        ReleaseSwap(projSwap[0]);
        ReleaseSwap(projSwap[1]);
        ReleaseSwap(quadSwap[0]);
        ReleaseSwap(quadSwap[1]);
        ReleaseSwap(menuSwap);
        if (inst && p_destroyInst) p_destroyInst(inst);
        inst = XR_NULL_HANDLE;
        sess = XR_NULL_HANDLE;
        space = XR_NULL_HANDLE;
        if (napTimer) { CloseHandle(napTimer); napTimer = nullptr; }
        ReleaseHud();
        if (menuSrv) menuSrv->Release();
        if (menuRtv) menuRtv->Release();
        if (menuTex) menuTex->Release();
        for (int e = 0; e < 2; e++) {
            if (sharpSrv[e]) sharpSrv[e]->Release();
            if (sharpRtv[e]) sharpRtv[e]->Release();
            if (sharpTex[e]) sharpTex[e]->Release();
        }
        if (alphaBlend) alphaBlend->Release();
        if (premulBlend) premulBlend->Release();
        if (noCull) noCull->Release();
        if (linearSamp) linearSamp->Release();
        if (pointSamp) pointSamp->Release();
        if (stageCb) stageCb->Release();
        if (casCb) casCb->Release();
        if (stagePs) stagePs->Release();
        if (stageVs) stageVs->Release();
        if (casPs) casPs->Release();
        if (casVs) casVs->Release();
        if (ctx) ctx->Release();
        if (dev) dev->Release();
        state.store(0);
        rlog::Write("XR OpenXR worker stopped (frames=%llu, pairs=%llu, repeated=%llu)",
                    statXrFrames, statSubmittedPairs, statRepeatedPairs);
    }
};

bool XrHost::Start(const std::string& modDir, const VrConfig& cfg, int stageTexW, int stageTexH, MenuDrawFn menuDraw) {
    if (m_impl) return IsReady();
    m_impl = new Impl();
    m_impl->modDir = modDir;
    m_impl->cfg = cfg;
    m_impl->menuDrawFn = std::move(menuDraw);
    m_impl->state.store(1);
    m_impl->xrThread = std::thread(&Impl::WorkerLoop, m_impl, stageTexW, stageTexH);
    return true;
}

void XrHost::Stop() {
    if (!m_impl) return;
    m_impl->stopFlag.store(true);
    m_impl->frameReadyCv.notify_all();
    if (m_impl->xrThread.joinable()) m_impl->xrThread.join();
    delete m_impl;
    m_impl = nullptr;
}

void XrHost::UpdateConfig(const VrConfig& cfg) {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lk(m_impl->cfgMtx);
    m_impl->cfg = cfg;
}

void XrHost::RequestRecenter() {
    if (m_impl) m_impl->wantRecenter.store(true);
}

void XrHost::RequestEyeDump(const std::string& basePath) {
    if (!m_impl) return;
    {
        std::lock_guard<std::mutex> lk(m_impl->dumpMtx);
        m_impl->dumpBasePath = basePath;
    }
    m_impl->wantDump.store(true);
}

bool XrHost::BeginGameFrame(XrFramePose& outPose, DWORD timeoutMs) {
    if (!m_impl || m_impl->state.load() != 2) return false;
    std::unique_lock<std::mutex> lk(m_impl->poseMtx);
    if (m_impl->latestFrameSeq == m_impl->consumedFrameSeq) {
        m_impl->frameReadyCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
            return m_impl->latestFrameSeq != m_impl->consumedFrameSeq || m_impl->stopFlag.load();
        });
    }
    m_impl->consumedFrameSeq = m_impl->latestFrameSeq;
    outPose = m_impl->latestPose;
    return outPose.running;
}

bool XrHost::WaitTick(uint64_t& tick, double& tickSec, int step, int cushion, DWORD timeoutMs, int& late) {
    if (!m_impl || m_impl->state.load() != 2) return false;
    Impl& x = *m_impl; std::unique_lock<std::mutex> lk(x.poseMtx);
    if (x.latestPose.tick < x.consumedTick) x.consumedTick = 0;
    const uint64_t want = x.consumedTick + (step < 1 ? 1 : step);
    if (!x.frameReadyCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return x.latestPose.tick >= want || x.stopFlag.load(); }) || x.latestPose.tick < want) return false;
    const uint64_t behind = x.latestPose.tick - want; late = (int)(behind > 99 ? 99 : behind);
    // a little behind: take the next tick anyway and catch up (pairs are shown a few ticks later); too far behind: skip to the newest
    x.consumedTick = tick = behind <= (uint64_t)(cushion < 0 ? 0 : cushion) ? want : x.latestPose.tick; tickSec = x.latestPose.tickSec; x.consumedFrameSeq = x.latestFrameSeq;
    return x.latestPose.running && tickSec > 0.003;
}
void XrHost::SetHold(int ticks) { if (m_impl) m_impl->holdWant.store(ticks < -1 ? -1 : ticks > Impl::kMaxHold ? Impl::kMaxHold : ticks); }
void XrHost::SetMenuLook(bool on) { if (m_impl) m_impl->menuLook.store(on); }
void XrHost::SetDoneCheck(bool on) { if (m_impl) m_impl->askDone.store(on); }
bool XrHost::DoneCheck() const { return m_impl && m_impl->askDone.load(); }
uint64_t XrHost::Unfinished() const { return m_impl ? m_impl->unfinished.load() : 0; }
std::string XrHost::HoldText() {
    if (!m_impl) return "no headset";
    char b[96]; const int w = m_impl->holdWant.load(); snprintf(b, sizeof b, "shown %d ticks after its own%s: on time %llu, late %llu", w < 0 ? m_impl->holdNow.load() : w, w < 0 ? " (auto)" : "", (unsigned long long)m_impl->onTime.exchange(0), (unsigned long long)m_impl->lateShown.exchange(0));
    return b;
}

void XrHost::CopyFromGameRenderThread(ID3D11Texture2D* gameEye0, ID3D11Texture2D* gameEye1, const XrFramePose& renderedPose) {
    if (!m_impl || m_impl->state.load() != 2 || !gameEye0 || !gameEye1) return;

    ID3D11Device* gameDev = nullptr;
    gameEye0->GetDevice(&gameDev);
    if (!gameDev) return;
    ID3D11DeviceContext* gameCtx = nullptr;
    gameDev->GetImmediateContext(&gameCtx);
    if (!gameCtx) { gameDev->Release(); return; }

    D3D11_TEXTURE2D_DESC td{};
    gameEye0->GetDesc(&td);

    std::lock_guard<std::mutex> lk(m_impl->ringMtx);
    if ((int)td.Width != m_impl->ringW || (int)td.Height != m_impl->ringH) {
        m_impl->pendingStageW.store((int)td.Width);
        m_impl->pendingStageH.store((int)td.Height);
        m_impl->wantResizeRing.store(true);
        gameCtx->Release();
        gameDev->Release();
        return;
    }

    // Lazily open shared handles on Unity's D3D11 device
    if (m_impl->openedGameDev != gameDev) {
        int okCnt = 0;
        HRESULT lastHr = S_OK;
        for (int s = 0; s < Impl::kRingSlots; s++) {
            for (int e = 0; e < 2; e++) {
                if (m_impl->ring[s].gameTex[e]) { m_impl->ring[s].gameTex[e]->Release(); m_impl->ring[s].gameTex[e] = nullptr; }
                if (m_impl->ring[s].sharedHandle[e]) {
                    lastHr = gameDev->OpenSharedResource(m_impl->ring[s].sharedHandle[e], __uuidof(ID3D11Texture2D), (void**)&m_impl->ring[s].gameTex[e]);
                    if (SUCCEEDED(lastHr) && m_impl->ring[s].gameTex[e]) okCnt++;
                }
            }
        }
        m_impl->openedGameDev = gameDev;
        if (m_impl->doneFence) { m_impl->doneFence->Release(); m_impl->doneFence = nullptr; }
        m_impl->doneNext = 0; for (auto& q : m_impl->ring) q.done = 0;
        ID3D11Device5* d5 = nullptr; ID3D11DeviceContext4* c4 = nullptr;
        gameDev->QueryInterface(__uuidof(ID3D11Device5), (void**)&d5); gameCtx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&c4);
        const HRESULT fr = d5 && c4 ? d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), (void**)&m_impl->doneFence) : E_NOINTERFACE;
        if (d5) d5->Release(); if (c4) c4->Release();
        rlog::Write("DONECHECK pictures are shown only when the graphics card has finished them: %s (0x%08lx)", m_impl->doneFence ? "ready" : "NOT available", (unsigned long)fr);
        rlog::Write("XR game render thread opened shared ring (%dx%d fmt=%d) on Unity device: %d/%d ok (lastHr=0x%08lx)",
                    m_impl->ringW, m_impl->ringH, (int)td.Format, okCnt, 2 * Impl::kRingSlots, (unsigned long)lastHr);
    }

    int slot = m_impl->ringWriteIdx;
    auto& rs = m_impl->ring[slot];
    if (rs.gameTex[0] && rs.gameTex[1]) {
        gameCtx->CopySubresourceRegion(rs.gameTex[0], 0, 0, 0, 0, gameEye0, 0, nullptr);
        gameCtx->CopySubresourceRegion(rs.gameTex[1], 0, 0, 0, 0, gameEye1, 0, nullptr);
        if (m_impl->doneFence) {
            ID3D11DeviceContext4* c4 = nullptr;
            if (SUCCEEDED(gameCtx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&c4))) { if (SUCCEEDED(c4->Signal(m_impl->doneFence, m_impl->doneNext + 1))) rs.done = ++m_impl->doneNext; c4->Release(); }
        }
        gameCtx->Flush();
        rs.pose = renderedPose;
        rs.seq = ++m_impl->ringWriteSeq;
        rs.valid = true;
        m_impl->ringLatestIdx = slot;
        m_impl->ringWriteIdx = (slot + 1) % Impl::kRingSlots;
    }

    gameCtx->Release();
    gameDev->Release();
}

// opening a menu must not remake the sheets: it only does if the page is bigger than any before
static bool HudFits(int tw, int th, bool page, int hudW, int hudH, int hud0W, int hud0H) { return page ? tw <= hud0W && th <= hud0H : tw == hudW && th == hudH; }
void XrHost::PrepareHud(int tw, int th, bool page) {
    if (!m_impl || m_impl->state.load() != 2) return;
    Impl& x = *m_impl; std::lock_guard<std::mutex> lk(x.hudMtx);
    if (HudFits(tw, th, page, x.hudW, x.hudH, x.hud0W, x.hud0H)) return;
    x.hudPendW.store(page && x.hudW ? x.hudW : tw); x.hudPendH.store(page && x.hudH ? x.hudH : th);
    x.hudPend0W.store(tw > x.hud0W ? tw : x.hud0W); x.hudPend0H.store(th > x.hud0H ? th : x.hud0H); x.wantHudResize.store(true);
}

void XrHost::CopyHudFromGameRenderThread(ID3D11Texture2D* const sheets[kHudSheets], bool page) {
    if (!m_impl || m_impl->state.load() != 2) return;
    Impl& x = *m_impl;
    std::unique_lock<std::mutex> lk(x.hudMtx);
    x.hudOf[x.ringWriteIdx] = x.hudLatest;            // the pair copied right after this
    if (!sheets || !sheets[0]) return;
    D3D11_TEXTURE2D_DESC td{}; sheets[0]->GetDesc(&td);
    const int tw = (int)td.Width, th = (int)td.Height;
    if (!HudFits(tw, th, page, x.hudW, x.hudH, x.hud0W, x.hud0H)) { lk.unlock(); PrepareHud(tw, th, page); return; }
    ID3D11Device* gd = nullptr; sheets[0]->GetDevice(&gd);
    if (!gd) return;
    if (x.hudOpenedDev != gd) {
        int ok = 0;
        for (Impl::HudSet& u : x.hud) for (int i = 0; i < Impl::kSheets; i++) {
            if (u.game[i]) { u.game[i]->Release(); u.game[i] = nullptr; }
            if (u.shared[i]) gd->OpenSharedResource(u.shared[i], __uuidof(ID3D11Texture2D), (void**)&u.game[i]);
            if (u.game[i]) ok++;
        }
        x.hudOpenedDev = gd;
        rlog::Write("XR HUD sheets opened on the game device: %d/%d", ok, Impl::kSheets * Impl::kRingSlots);
    }
    const int w = (x.hudLatest + 1) % Impl::kRingSlots; Impl::HudSet& u = x.hud[w];
    ID3D11DeviceContext* gc = nullptr; gd->GetImmediateContext(&gc);
    if (gc) {
        for (int i = 0; i < Impl::kSheets; i++) {
            u.has[i] = sheets[i] && u.game[i];
            if (u.has[i]) gc->CopySubresourceRegion(u.game[i], 0, 0, 0, 0, sheets[i], 0, nullptr);
        }
        gc->Release();                                 // flushed with the eye pair
        u.useW = tw; u.useH = th; u.page = page;
        x.hudLatest = w; x.hudOf[x.ringWriteIdx] = w;
        x.hudCopies.fetch_add(1); x.hudLastTick.store(GetTickCount());
    }
    gd->Release();
}


void XrHost::ResizeStageTextures(int newW, int newH) {
    if (!m_impl) return;
    if (newW > 64 && newH > 64 && (newW != m_impl->ringW || newH != m_impl->ringH)) {
        m_impl->pendingStageW.store(newW);
        m_impl->pendingStageH.store(newH);
        m_impl->wantResizeRing.store(true);
    }
}

XrHostStats XrHost::GetStats() const {
    XrHostStats st{};
    if (!m_impl) return st;
    st.state = m_impl->state.load();
    st.sessionState = m_impl->xrSessionState;
    st.focused = (m_impl->xrSessionState == XR_SESSION_STATE_FOCUSED);
    st.isVirtualDesktop = m_impl->isVirtualDesktop;
    st.isSteamVR = m_impl->isSteamVR;
    st.activeLayerMode = m_impl->loggedLayerMode >= 0 ? m_impl->loggedLayerMode : 1;
    st.recW = m_impl->recW;
    st.recH = m_impl->recH;
    st.periodMs = m_impl->lastPeriodMs;
    st.eyeTanSpan = m_impl->eyeTanSpan;
    st.xrFrames = m_impl->statXrFrames;
    st.submittedPairs = m_impl->statSubmittedPairs;
    st.repeatedPairs = m_impl->statRepeatedPairs;
    st.runtimeName = m_impl->runtimeName;
    st.systemName = m_impl->systemName;
    st.statusText = m_impl->statusText;
    return st;
}

bool XrHost::IsReady() const {
    return m_impl && m_impl->state.load() == 2;
}

int XrHost::RecommendedStageWidth(float stageWidth, float stageDistance, float resScale) const {
    if (!m_impl || m_impl->recW <= 0 || m_impl->eyeTanSpan <= 0.1f) return 2560;
    float w = m_impl->recW * (stageWidth / fmaxf(stageDistance, 0.3f)) / m_impl->eyeTanSpan * resScale;
    int iw = ((int)roundf(w) / 16) * 16;
    if (iw < 480) iw = 480;   // was 1280: everything below ~90 % on the slider then did nothing (JJ 2026-12-24)
    if (iw > 3840) iw = 3840;
    return iw;
}
