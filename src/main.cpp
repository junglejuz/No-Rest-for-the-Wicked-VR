// NrtwVR - native same-frame stereo diorama VR mod for No Rest for the Wicked (Unity 6000.3 IL2CPP, MoonRenderPipeline).
// Built on our ReplacedVR template (winhttp proxy + IL2CPP name lookups + D3D11 headset link + shared VR panel kit).
//
// Stereo route (R1 native, PLAN.md section 3): hook MoonRenderPipelineView.Render(context, camera, cameraUI). For the game
// view, render the frame twice with two views of our own (same ViewType and owner as the game's view, so each eye keeps
// its own TAA / DLSS / history buffers), each from one eye of the same headset pose sample, into two eye images.
// Static facts behind this: global-metadata.dat names (PLAN.md "Engine facts"). Everything is re-checked live and logged.
#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <xinput.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"
#include "il2cpp_api.h"
#include "loadhold.hpp"
#include "log.h"
#include "rebuild.hpp"
#include "test_run.hpp"
#include "vr_menu.h"
#include "xr_host.h"

#define NRTWVR_VERSION "0.1.0"

namespace {

constexpr int kEventSubmitXr = 2001;
constexpr int kEventDumpEyes = 1001;

struct Vec3 { float x, y, z; };
struct Vec4 { float x, y, z, w; };
struct Mat4 {
    float m[16];
    float& at(int row, int col) { return m[col * 4 + row]; }
    float at(int row, int col) const { return m[col * 4 + row]; }
};

static Mat4 MatMul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) sum += a.at(row, k) * b.at(k, col);
            r.at(row, col) = sum;
        }
    return r;
}

static Mat4 MatTranslate(float tx, float ty, float tz) {
    Mat4 m{};
    m.at(0, 0) = 1.0f; m.at(1, 1) = 1.0f; m.at(2, 2) = 1.0f; m.at(3, 3) = 1.0f;
    m.at(0, 3) = tx;   m.at(1, 3) = ty;   m.at(2, 3) = tz;
    return m;
}

// Rotate a vector by the inverse of a yaw-only quaternion (0, qy, 0, qw)
static Vec3 RotateInvYaw(float qy, float qw, Vec3 v) {
    float y = -qy;
    float tx = 2.0f * (y * v.z);
    float tz = 2.0f * (-y * v.x);
    return { v.x + qw * tx + y * tz, v.y, v.z + qw * tz - y * tx };
}

// Off-axis projection through the flat camera's rectangle at distance dist*(1+popOut), seen from eye (ex,ey,ez) in camera space.
// Same maths as ReplacedVR / OriVR (EyeProjection): the stage is a window, the eye looks through it.
static Mat4 BuildOffAxisProjection(const Mat4& flatProj, float nearPlane, float dist, float eyeX, float eyeY, float eyeZ, float popOut) {
    float p00Raw = flatProj.at(0, 0), p11Raw = flatProj.at(1, 1);
    float p00 = fabsf(p00Raw), p11 = fabsf(p11Raw);
    if (p00 < 1e-4f || p11 < 1e-4f) return flatProj;
    float sgnX = (p00Raw < 0.0f) ? -1.0f : 1.0f;
    float sgnY = (p11Raw < 0.0f) ? -1.0f : 1.0f;
    float dGlass = fmaxf(dist * (1.0f + popOut), nearPlane * 2.0f);
    float halfW = dGlass / p00, halfH = dGlass / p11;
    float maxEx = halfW * 0.85f, maxEy = halfH * 0.85f;
    if (eyeX > maxEx) eyeX = maxEx;
    if (eyeX < -maxEx) eyeX = -maxEx;
    if (eyeY > maxEy) eyeY = maxEy;
    if (eyeY < -maxEy) eyeY = -maxEy;
    float eyeDist = fmaxf(dGlass + eyeZ, dGlass * 0.25f);
    float scale = nearPlane / eyeDist;
    float l = (-halfW - eyeX) * scale, r = (halfW - eyeX) * scale;
    float b = (-halfH - eyeY) * scale, t = (halfH - eyeY) * scale;
    Mat4 p{};
    p.at(0, 0) = sgnX * (2.0f * nearPlane / (r - l));
    p.at(0, 2) = sgnX * ((r + l) / (r - l));
    p.at(1, 1) = sgnY * (2.0f * nearPlane / (t - b));
    p.at(1, 2) = sgnY * ((t + b) / (t - b));
    p.at(2, 2) = flatProj.at(2, 2);
    p.at(2, 3) = flatProj.at(2, 3);
    p.at(3, 2) = flatProj.at(3, 2);
    return p;
}

// ---- paths, config, singletons ----
HMODULE g_self = nullptr;
std::string g_modDir, g_captureDir, g_cmdPath, g_iniPath;
VrConfig g_cfg;
std::mutex g_cfgMtx;
XrHost g_xr;
VrMenu g_menu;
il2cpp::Api g_il2cpp;
std::atomic<bool> g_il2cppReady{false};
std::atomic<bool> g_initStarted{false};
DWORD g_startTick = 0;

struct UnityRefs {
    Il2CppClass *cObject = nullptr, *cComponent = nullptr, *cCamera = nullptr, *cTransform = nullptr, *cRenderTexture = nullptr;
    Il2CppClass *cTime = nullptr, *cQualitySettings = nullptr, *cApplication = nullptr, *cScreen = nullptr, *cSystemInfo = nullptr;
    Il2CppClass *cCommandBuffer = nullptr, *cRenderTargetIdentifier = nullptr, *cGraphics = nullptr;
    Il2CppClass *cPipeline = nullptr, *cView = nullptr;

    const MethodInfo *mObjGetName = nullptr, *mObjSetHideFlags = nullptr, *mObjDestroy = nullptr;
    const MethodInfo *mCompGetTransform = nullptr;
    const MethodInfo *mTransGetPosition = nullptr, *mTransSetPosition = nullptr, *mTransGetForward = nullptr, *mTransGetRight = nullptr, *mTransGetUp = nullptr;
    const MethodInfo *mCamGetWorldToCam = nullptr, *mCamSetWorldToCam = nullptr, *mCamResetWorldToCam = nullptr;
    const MethodInfo *mCamGetProj = nullptr, *mCamSetProj = nullptr, *mCamResetProj = nullptr;
    const MethodInfo *mCamGetPixelW = nullptr, *mCamGetPixelH = nullptr, *mCamGetFov = nullptr, *mCamSetFov = nullptr, *mCamGetNear = nullptr, *mCamGetFar = nullptr;
    const MethodInfo *mCamGetOrtho = nullptr, *mCamGetTargetTex = nullptr, *mCamSetTargetTex = nullptr;
    const MethodInfo *mRtCtor3 = nullptr, *mRtCreate = nullptr, *mRtRelease = nullptr, *mRtIsCreated = nullptr, *mRtGetWidth = nullptr, *mRtGetHeight = nullptr;
    const MethodInfo *mCmdCtor = nullptr, *mCmdClear = nullptr, *mCmdBlitTex = nullptr, *mCmdIssuePlugin = nullptr;
    const MethodInfo *mGfxExecCmd = nullptr, *mGfxBlitToRt = nullptr, *mRtidFromTex = nullptr, *mCtxExecCmd = nullptr;
    bool rtidFromTexIsCtor = false;
    int32_t rtidValSize = 0;
    const MethodInfo *mTimeGetTime = nullptr, *mTimeGetTimeScale = nullptr, *mTimeSetTimeScale = nullptr;
    const MethodInfo *mQualGetVSync = nullptr, *mQualSetVSync = nullptr, *mAppGetTargetFps = nullptr, *mAppSetTargetFps = nullptr;
    const MethodInfo *mScreenGetW = nullptr, *mScreenGetH = nullptr, *mSysGetDeviceType = nullptr;

    // MoonRenderPipelineView (names from global-metadata.dat, PLAN.md "Engine facts")
    const MethodInfo *mViewRender = nullptr, *mViewCtor = nullptr, *mViewDispose = nullptr, *mViewIsGameView = nullptr;
    const MethodInfo *mViewGetPivot = nullptr;
    std::string viewPivotType;
    FieldInfo *fViewType = nullptr, *fViewOwner = nullptr, *fViewCamera = nullptr, *fViewOutputRT = nullptr;
    std::string viewOutputRTType;
    const MethodInfo *mPipeForceTemporalReset = nullptr;
    const MethodInfo *mViewCurvedEnabled = nullptr, *mViewSetupCurved = nullptr;
    const MethodInfo *mCmdSetRT = nullptr, *mCmdClearRT = nullptr;
    FieldInfo *fViewCurvedProj = nullptr;

    using fn_GetNativeTexPtrInjected = void* (*)(void* cachedPtr);
    fn_GetNativeTexPtrInjected icallGetNativeTexPtr = nullptr;
    FieldInfo* fObjCachedPtr = nullptr;
} g_u;

template <typename T> static T GetValField(Il2CppObject* obj, FieldInfo* field) {
    T out{};
    if (!obj || !field) return out;
    memcpy(&out, reinterpret_cast<uint8_t*>(obj) + g_il2cpp.field_get_offset(field), sizeof(T));
    return out;
}
static Il2CppObject* GetRefField(Il2CppObject* obj, FieldInfo* field) { return GetValField<Il2CppObject*>(obj, field); }

// ---- live state ----
std::atomic<bool> g_vrEnabled{true};
std::atomic<bool> g_vrStarted{false};
std::atomic<bool> g_isD3D11{false};
std::atomic<int>  g_deviceType{-1};
std::atomic<bool> g_menuBlocksGame{false};
std::atomic<bool> g_wantMenuPauseApply{false};
std::atomic<bool> g_menuPauseTarget{false};
std::atomic<bool> g_wantProbe{false};
std::atomic<bool> g_wantViewReset{false};
std::atomic<bool> g_stereoOff{false};
std::atomic<int> g_copyRoute{0};          // how eye pairs reach the headset: 0 = at the game's Present (default), 1 = Unity plugin event in the render context, 2 = plugin event via Graphics.ExecuteCommandBuffer
std::atomic<uint64_t> g_routeSince{0};    // g_vrPairs when the route was last set (auto fallback)
std::atomic<int> g_routeAutoSwitches{0};
std::atomic<int> g_selfcheckRetry{0};      // 1 = last self-check pair was a dark scene: try again later
std::atomic<int> g_selfcheckTries{0};
std::atomic<bool> g_stereoRetryPending{false};
// Curved world (the game bends the world away from the camera and draws bent geometry with its own m_curvedWorldProjMatrix,
// built from the camera fov = without our off-axis shift -> the ground got ~22 px less eye offset than objects, run 4).
std::atomic<bool> g_curvedOff{false};      // "curved 0": the game's curved world off while VR runs
std::atomic<bool> g_curvedFix{true};       // "curvedfix 1": give the curved projection our per-eye off-axis shift
std::atomic<bool> g_hudInEyes{true};
// Run 5 (LIVE, captures/run5 D-F): the engine ignores camera.projectionMatrix for almost everything (builds its own from the fov),
// so the off-axis column never took effect: every disparity negative, scaling with focus, nothing at zero = the world floated out
// of the window. Default now: leave the game's projection alone, move only the camera, and do the window mapping in 2D when
// the eye picture is drawn in the headset (identical view, same for every surface). "offaxis 1" = the old projection method.
std::atomic<bool> g_offAxisProj{false};
std::atomic<bool> g_wantCamLog{false};
// Run 7: menus/logos/loading use narrow-fov art cameras (artCamera fov 12.4) or ortho ones; the window mapping zoomed them
// ("zoomed into a portion, hurts your eyes"), and their UI (logo) went into the HUD panel. Only the wide gameplay camera gets 3D.
bool g_camIsGameplay = false;
// OVERSCAN: leaning or moving closer lets you see past the edges of the game's own lens (black borders, HUD hanging outside the picture).
// Each eye is drawn this much wider than the window and cropped back; 1.15 covers ~23 cm sideways, 15 cm up/down, 39 cm closer.
std::atomic<float> g_overscan{1.15f};       // `overscan <x>`, 1 = off
std::atomic<bool> g_ownLeft{true};         // left eye drawn by the game's own view (`ownleft 0|1`)
Mat4 g_curEyeProj{};                        // projection of the eye being rendered (valid while g_inEyeRender)
int g_curEye = -1;
int g_curvedLogLeft = 4;
std::atomic<uint64_t> g_pluginCalls{0}, g_presentCopies{0}, g_presentCalls{0};     // "copyvia 1": run our copies with Graphics.ExecuteCommandBuffer instead of the render context      // "stereo 0": both eyes from the centre (flat stage, still through our eye views)
float g_savedTimeScale = 1.0f;
bool g_timeScaleHeld = false;
std::atomic<float> g_pauseSpeed{0.001f};   // `pausespeed <x>`: game speed while the VR panel is open (0 = the old way, brings the crash back)

bool g_inEyeRender = false;                // re-entrancy guard: our own views' Render calls pass straight through
XrFramePose g_currentRenderPose{};
std::string g_lastCamSig;
std::string g_statusLine = "starting";

enum class DiagJobKind { None, EyeCheck, Stereo };
struct DiagJob { DiagJobKind kind = DiagJobKind::None; int warmupLeft = 0; float stereoSep = 0.064f; std::string tag; };
std::mutex g_diagMtx;
DiagJob g_diagJob;

// Unity resources (GC handles keep them alive)
Il2CppObject* g_eyeRT[2] = {nullptr, nullptr};
uintptr_t g_eyeRTGc[2] = {0, 0};
int g_eyeRTW = 0, g_eyeRTH = 0;
std::vector<uint8_t> g_eyeRtidBytes[2];
Il2CppObject* g_cmd = nullptr;
uintptr_t g_cmdGc = 0;
Il2CppObject* g_eyeView[2] = {nullptr, nullptr};
// HUD sheet: the game's UI camera rendered once per frame by a third view of ours into a transparent texture
Il2CppObject* g_hudRT = nullptr; uintptr_t g_hudRTGc = 0; int g_hudRTW = 0, g_hudRTH = 0;
std::vector<uint8_t> g_hudRtidBytes;
Il2CppObject* g_hudView = nullptr; uintptr_t g_hudViewGc = 0;
int g_loadThisFrame = 0;   // ld::Show: the loading screen, or its last picture held (loadhold.hpp)
bool g_hudThisFrame = false, g_pageThisFrame = false;   // page: a menu page is on its own layer this frame (menupage.hpp)
uint64_t g_hudCheckAt = 0;
uint64_t g_hudRenders = 0, g_hudFailures = 0;
std::atomic<bool> g_hudSelfCheck{false}, g_markCheck{false};   // g_markCheck: save the world-attached sheets too
std::atomic<bool> g_hudPanelOk{true};
uintptr_t g_eyeViewGc[2] = {0, 0};
Il2CppObject* g_eyeViewOwner = nullptr;
int g_eyeViewType = -1;

struct PendingXrCopy { ID3D11Texture2D* tex[2] = {nullptr, nullptr}; XrFramePose pose{}; ID3D11Texture2D* hud = nullptr; rb::Job job; bool page = false; int load = 0; };   // job: Stereo Rebuild, which eye was drawn
static void ReleaseCopy(PendingXrCopy& c) { if (c.tex[0]) c.tex[0]->Release(); if (c.tex[1]) c.tex[1]->Release(); if (c.hud) c.hud->Release(); c = {}; }
std::mutex g_xrCopyMtx;
std::vector<PendingXrCopy> g_pendingXrCopies;
struct PendingDump { ID3D11Texture2D* tex[2] = {nullptr, nullptr}; std::string tag; bool makeAnaglyph = false; };
std::mutex g_dumpMtx;
std::vector<PendingDump> g_pendingDumps;

// telemetry
uint64_t g_viewRenders = 0, g_gameViewRenders = 0, g_vrPairs = 0, g_eyeFailures = 0;
DWORD g_lastStatTick = 0;
uint64_t g_lastStatPairs = 0, g_lastStatGameViews = 0;
float g_lastGameTime = 0.0f;
double g_accumEyeCpuMs = 0.0;
int g_accumEyeSamples = 0;
int g_frameCounter = 0;
bool g_appliedPacingOnce = false;
float g_lastFocus = 0.0f;
const char* g_lastFocusSrc = "none";
Vec3 g_lastPivot{};

// ---- IL2CPP invoke helpers ----
template <typename T> static bool InvokeRetValue(const MethodInfo* m, void* obj, void** params, T& out) {
    if (!m) return false;
    Il2CppObject* exc = nullptr;
    Il2CppObject* res = g_il2cpp.runtime_invoke(m, obj, params, &exc);
    if (exc || !res) return false;
    void* unboxed = g_il2cpp.object_unbox(res);
    if (!unboxed) return false;
    memcpy(&out, unboxed, sizeof(T));
    return true;
}
static Il2CppObject* InvokeRetObj(const MethodInfo* m, void* obj, void** params) {
    if (!m) return nullptr;
    Il2CppObject* exc = nullptr;
    Il2CppObject* res = g_il2cpp.runtime_invoke(m, obj, params, &exc);
    return exc ? nullptr : res;
}
static bool InvokeVoid(const MethodInfo* m, void* obj, void** params) {
    if (!m) return false;
    Il2CppObject* exc = nullptr;
    g_il2cpp.runtime_invoke(m, obj, params, &exc);
    return exc == nullptr;
}
static std::string GetObjName(Il2CppObject* obj) {
    if (!obj || !g_u.mObjGetName) return "<null>";
    Il2CppObject* res = InvokeRetObj(g_u.mObjGetName, obj, nullptr);
    return res ? g_il2cpp.ToUtf8(reinterpret_cast<Il2CppString*>(res)) : "<err>";
}
static bool IsUnityObjAlive(Il2CppObject* obj) {
    if (!obj) return false;
    if (!g_u.fObjCachedPtr) return true;
    return GetValField<void*>(obj, g_u.fObjCachedPtr) != nullptr;
}
static void* GetNativeTexPtr(Il2CppObject* rt) {
    if (!rt || !g_u.icallGetNativeTexPtr || !g_u.fObjCachedPtr) return nullptr;
    void* cached = GetValField<void*>(rt, g_u.fObjCachedPtr);
    return cached ? g_u.icallGetNativeTexPtr(cached) : nullptr;
}
static const MethodInfo* FindMethod(Il2CppClass* c, const char* name, int params, const char* p0Contains = nullptr) {
    if (!c) return nullptr;
    void* iter = nullptr;
    while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &iter)) {
        const char* mn = g_il2cpp.method_get_name(m);
        if (!mn || strcmp(mn, name) != 0) continue;
        if (params >= 0 && (int)g_il2cpp.method_get_param_count(m) != params) continue;
        if (p0Contains && g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)).find(p0Contains) == std::string::npos) continue;
        return m;
    }
    return nullptr;
}

// ---- class layout dump (command "dumpclass <Name>", "findclass <text>") ----
static void DumpClass(const char* name) {
    const char* img = nullptr;
    Il2CppClass* c = g_il2cpp.FindClassAnywhere(nullptr, name, &img);
    if (!c) { rlog::Write("DUMP class '%s' not found", name); return; }
    rlog::Write("DUMP class %s.%s (image %s, instance size %d)", g_il2cpp.class_get_namespace(c), name, img ? img : "?",
                g_il2cpp.class_instance_size(c));
    void* it = nullptr;
    while (FieldInfo* f = g_il2cpp.class_get_fields(c, &it)) {
        int flags = g_il2cpp.field_get_flags(f);
        rlog::Write("DUMP   field %-40s %-60s off=0x%zx%s", g_il2cpp.field_get_name(f), g_il2cpp.TypeName(g_il2cpp.field_get_type(f)).c_str(),
                    g_il2cpp.field_get_offset(f), (flags & 0x10) ? " static" : "");
    }
    it = nullptr;
    while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &it)) {
        std::string sig = g_il2cpp.TypeName(g_il2cpp.method_get_return_type(m)) + " " + g_il2cpp.method_get_name(m) + "(";
        uint32_t pc = g_il2cpp.method_get_param_count(m);
        for (uint32_t i = 0; i < pc; i++) {
            if (i) sig += ", ";
            sig += g_il2cpp.TypeName(g_il2cpp.method_get_param(m, i));
            const char* pn = g_il2cpp.method_get_param_name ? g_il2cpp.method_get_param_name(m, i) : nullptr;
            if (pn) { sig += " "; sig += pn; }
        }
        sig += ")";
        rlog::Write("DUMP   method %s @%p", sig.c_str(), m->methodPointer);
    }
}
static void FindClasses(const char* text) {
    int n = 0;
    g_il2cpp.ForEachClass([&](const Il2CppImage* img, Il2CppClass* c) {
        const char* cn = g_il2cpp.class_get_name(c);
        if (cn && strstr(cn, text)) {
            rlog::Write("FIND %s.%s (%s)", g_il2cpp.class_get_namespace(c), cn, g_il2cpp.image_get_name(img));
            if (++n >= 200) return false;
        }
        return true;
    });
    rlog::Write("FIND '%s': %d classes%s", text, n, n >= 200 ? " (stopped at 200)" : "");
}

// ---- BMP dumps on the render thread ----
static bool WriteBmp24(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb) {
    CreateDirectoryA(g_captureDir.c_str(), nullptr);
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    int pad = (4 - (w * 3) % 4) % 4, stride = w * 3 + pad;
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + stride * h;
    ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 24;
    fwrite(&fh, 1, sizeof(fh), f); fwrite(&ih, 1, sizeof(ih), f);
    std::vector<uint8_t> row(stride, 0);
    for (int y = 0; y < h; y++) {
        const uint8_t* src = &rgb[(size_t)y * w * 3];
        for (int x = 0; x < w; x++) { row[x * 3 + 0] = src[x * 3 + 2]; row[x * 3 + 1] = src[x * 3 + 1]; row[x * 3 + 2] = src[x * 3 + 0]; }
        fwrite(row.data(), 1, stride, f);
    }
    fclose(f);
    return true;
}
static bool ReadbackD3D11(ID3D11Texture2D* tex, int& outW, int& outH, std::vector<uint8_t>& outRgb) {
    if (!tex) return false;
    ID3D11Device* dev = nullptr; tex->GetDevice(&dev);
    if (!dev) return false;
    ID3D11DeviceContext* ctx = nullptr; dev->GetImmediateContext(&ctx);
    if (!ctx) { dev->Release(); return false; }
    D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
    outW = (int)td.Width; outH = (int)td.Height;
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0; sd.MipLevels = 1; sd.ArraySize = 1;
    ID3D11Texture2D* stg = nullptr;
    bool ok = false;
    if (SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &stg)) && stg) {
        ctx->CopySubresourceRegion(stg, 0, 0, 0, 0, tex, 0, nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map)) && map.pData) {
            outRgb.resize((size_t)outW * outH * 3);
            for (int y = 0; y < outH; y++) {
                const uint8_t* s = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
                uint8_t* d = &outRgb[(size_t)y * outW * 3];
                for (int x = 0; x < outW; x++) { d[x * 3 + 0] = s[x * 4 + 0]; d[x * 3 + 1] = s[x * 4 + 1]; d[x * 3 + 2] = s[x * 4 + 2]; }
            }
            ctx->Unmap(stg, 0);
            ok = true;
        }
        stg->Release();
    }
    ctx->Release(); dev->Release();
    return ok;
}

static void RenderThreadWork(int eventId) {
    if (eventId == kEventSubmitXr) {
        std::vector<PendingXrCopy> copies;
        { std::lock_guard<std::mutex> lk(g_xrCopyMtx); copies.swap(g_pendingXrCopies); }
        if (!copies.empty()) {
            g_xr.CopyFromGameRenderThread(copies.back().tex[0], copies.back().tex[1], copies.back().pose);
            if (copies.back().hud) { ID3D11Texture2D* one4[XrHost::kHudSheets] = { copies.back().hud }; g_xr.CopyHudFromGameRenderThread(one4); }
        }
        for (auto& c : copies) ReleaseCopy(c);
    } else if (eventId == kEventDumpEyes) {
        std::vector<PendingDump> jobs;
        { std::lock_guard<std::mutex> lk(g_dumpMtx); jobs.swap(g_pendingDumps); }
        for (auto& d : jobs) {
            int w0 = 0, h0 = 0, w1 = 0, h1 = 0;
            std::vector<uint8_t> rgb0, rgb1;
            bool ok0 = ReadbackD3D11(d.tex[0], w0, h0, rgb0), ok1 = ReadbackD3D11(d.tex[1], w1, h1, rgb1);
            if (d.tex[0]) d.tex[0]->Release();
            if (d.tex[1]) d.tex[1]->Release();
            if (!ok0 || !ok1 || w0 != w1 || h0 != h1) { rlog::Write("CAPTURE %s failed (readback %d/%d)", d.tag.c_str(), ok0, ok1); continue; }
            WriteBmp24(g_captureDir + "\\" + d.tag + "_left.bmp", w0, h0, rgb0);
            WriteBmp24(g_captureDir + "\\" + d.tag + "_right.bmp", w0, h0, rgb1);
            size_t px = (size_t)w0 * h0, diffPx = 0;
            int maxDiff = 0;
            double sumDiff = 0.0, sumL = 0.0, sumR = 0.0;
            std::vector<uint8_t> diffImg(px * 3, 0), anaglyph(d.makeAnaglyph ? px * 3 : 0, 0);
            for (size_t i = 0; i < px; i++) {
                int lr = rgb0[i * 3], lg = rgb0[i * 3 + 1], lb = rgb0[i * 3 + 2];
                int rr = rgb1[i * 3], rg = rgb1[i * 3 + 1], rb = rgb1[i * 3 + 2];
                sumL += (lr + lg + lb) / 3.0; sumR += (rr + rg + rb) / 3.0;
                int dr = abs(lr - rr), dg = abs(lg - rg), db = abs(lb - rb);
                int m = dr > dg ? dr : dg; if (db > m) m = db;
                if (m > 0) diffPx++;
                if (m > maxDiff) maxDiff = m;
                sumDiff += (dr + dg + db) / 3.0;
                int v = m * 8; if (v > 255) v = 255;
                diffImg[i * 3] = (uint8_t)v; diffImg[i * 3 + 1] = (uint8_t)(v / 2);
                if (d.makeAnaglyph) { anaglyph[i * 3] = (uint8_t)lr; anaglyph[i * 3 + 1] = (uint8_t)rg; anaglyph[i * 3 + 2] = (uint8_t)rb; }
            }
            WriteBmp24(g_captureDir + "\\" + d.tag + "_diff8x.bmp", w0, h0, diffImg);
            if (d.makeAnaglyph) WriteBmp24(g_captureDir + "\\" + d.tag + "_anaglyph.bmp", w0, h0, anaglyph);
            const double mL = sumL / (double)px, mR = sumR / (double)px, dPct = 100.0 * (double)diffPx / (double)px, mAbs = sumDiff / (double)px;
            rlog::Write("CAPTURE %s %dx%d: meanL=%.1f meanR=%.1f diffPx=%.2f%% meanAbs=%.3f maxAbs=%d", d.tag.c_str(), w0, h0, mL, mR, dPct, mAbs, maxDiff);
            // Self-check verdicts (memory self-check-before-jj): black eyes, a same-spot pair that differs, a stereo pair that does not
            const bool black = mL < 2.0 || mR < 2.0;
            if (black && d.tag.find("auto_") == 0) {
                rlog::Write("SELFCHECK %s skipped: dark scene (mean %.1f) - trying again in ~20 s", d.tag.c_str(), mL);
                g_selfcheckRetry.store(1);
                continue;
            }
            if (d.tag.find("eyecheck") != std::string::npos) {
                // Rain and film grain differ per eye pixel by pixel (mean ~1.0, harmless): compare 16x16 block averages instead.
                double blk = 0; int nb = 0;
                for (int by = 0; by + 16 <= h0; by += 16) for (int bx = 0; bx + 16 <= w0; bx += 16) {
                    int s = 0;
                    for (int y = by; y < by + 16; y++) { const size_t o = ((size_t)y * w0 + bx) * 3; for (int k = 0; k < 48; k++) s += rgb0[o + k] - rgb1[o + k]; }
                    blk += abs(s) / 768.0; nb++;
                }
                if (nb) blk /= nb;
                rlog::Write("SELFCHECK same-spot pair: %s (black=%d, area diff %.3f, pixel diff %.3f; expected area diff ~0: both eyes from one spot through two eye views)",
                            (!black && blk < 0.4) ? "PASS" : "FAIL", black ? 1 : 0, blk, mAbs);
            }
            else if (d.tag.find("stereoshot") != std::string::npos)
                rlog::Write("SELFCHECK stereo pair: %s (black=%d, %.2f%% of pixels differ; expected > 1%%: eyes 6.4 cm apart see different pictures)",
                            (!black && dPct > 1.0) ? "PASS" : "FAIL", black ? 1 : 0, dPct);
        }
    }
}

// Unity plugin-event entry (routes 1/2): counts calls so the log shows whether Unity ever ran it
static void __stdcall RenderThreadCallback(int eventId, void* /*data*/) {
    if (g_pluginCalls.fetch_add(1) == 0) rlog::Write("COPY Unity plugin event ran for the first time (render thread %lu)", GetCurrentThreadId());
    RenderThreadWork(eventId);
}

static bool MakeRtidFromTexture(Il2CppObject* tex, std::vector<uint8_t>& outBytes) {
    if (!tex || !g_u.mRtidFromTex || g_u.rtidValSize <= 0) return false;
    outBytes.assign((size_t)g_u.rtidValSize, 0);
    void* args[1] = { tex };
    if (!g_u.rtidFromTexIsCtor) {
        Il2CppObject* boxed = InvokeRetObj(g_u.mRtidFromTex, nullptr, args);
        if (!boxed) return false;
        void* unboxed = g_il2cpp.object_unbox(boxed);
        if (!unboxed) return false;
        memcpy(outBytes.data(), unboxed, (size_t)g_u.rtidValSize);
        return true;
    }
    return InvokeVoid(g_u.mRtidFromTex, outBytes.data(), args);
}

static bool EnsureCmd() {
    if (g_cmd && IsUnityObjAlive(g_cmd)) return true;
    if (!g_u.cCommandBuffer || !g_u.mCmdCtor) return false;
    Il2CppObject* c = g_il2cpp.object_new(g_u.cCommandBuffer);
    if (!c || !InvokeVoid(g_u.mCmdCtor, c, nullptr)) return false;
    if (g_cmdGc) g_il2cpp.gchandle_free(g_cmdGc);
    g_cmd = c;
    g_cmdGc = g_il2cpp.gchandle_new(c, false);
    return true;
}

static bool EnsureEyeRTs(int w, int h) {
    if (!EnsureCmd()) return false;
    if (g_eyeRT[0] && g_eyeRT[1] && g_eyeRTW == w && g_eyeRTH == h && IsUnityObjAlive(g_eyeRT[0]) && IsUnityObjAlive(g_eyeRT[1])) {
        bool c0 = false, c1 = false;
        InvokeRetValue(g_u.mRtIsCreated, g_eyeRT[0], nullptr, c0);
        InvokeRetValue(g_u.mRtIsCreated, g_eyeRT[1], nullptr, c1);
        if (!c0) InvokeVoid(g_u.mRtCreate, g_eyeRT[0], nullptr);
        if (!c1) InvokeVoid(g_u.mRtCreate, g_eyeRT[1], nullptr);
        if (GetNativeTexPtr(g_eyeRT[0]) && GetNativeTexPtr(g_eyeRT[1])) return true;
    }
    if (!g_u.cRenderTexture || !g_u.mRtCtor3 || !g_u.mRtCreate) return false;
    for (int i = 0; i < 2; i++) {
        if (g_eyeRT[i]) {
            if (IsUnityObjAlive(g_eyeRT[i])) {
                InvokeVoid(g_u.mRtRelease, g_eyeRT[i], nullptr);
                void* dArgs[1] = { g_eyeRT[i] };
                InvokeVoid(g_u.mObjDestroy, nullptr, dArgs);
            }
            if (g_eyeRTGc[i]) { g_il2cpp.gchandle_free(g_eyeRTGc[i]); g_eyeRTGc[i] = 0; }
            g_eyeRT[i] = nullptr;
        }
        Il2CppObject* rt = g_il2cpp.object_new(g_u.cRenderTexture);
        if (!rt) return false;
        int depth = 24; // the camera may render straight into it (capture mode 0), so give it a depth buffer
        void* args[3] = { &w, &h, &depth };
        if (!InvokeVoid(g_u.mRtCtor3, rt, args)) return false;
        int hideAndDontSave = 61; // survive Resources.UnloadUnusedAssets on level loads (ReplacedVR 1.0.1 lesson)
        void* hfArgs[1] = { &hideAndDontSave };
        InvokeVoid(g_u.mObjSetHideFlags, rt, hfArgs);
        bool created = false;
        InvokeRetValue(g_u.mRtCreate, rt, nullptr, created);
        g_eyeRT[i] = rt;
        g_eyeRTGc[i] = g_il2cpp.gchandle_new(rt, false);
        if (!MakeRtidFromTexture(rt, g_eyeRtidBytes[i])) return false;
    }
    g_eyeRTW = w; g_eyeRTH = h;
    rlog::Write("EYERT allocated %dx%d x2", w, h);
    g_xr.ResizeStageTextures(w, h);
    return true;
}

static void DropEyeViews(const char* why) {
    for (int i = 0; i < 2; i++) {
        if (g_eyeView[i] && g_u.mViewDispose) {
            if (!InvokeVoid(g_u.mViewDispose, g_eyeView[i], nullptr)) rlog::Write("EYES disposing eye view %d threw", i);
        }
        if (g_eyeViewGc[i]) { g_il2cpp.gchandle_free(g_eyeViewGc[i]); g_eyeViewGc[i] = 0; }
        g_eyeView[i] = nullptr;
    }
    if (g_eyeViewOwner) rlog::Write("EYES eye views dropped: %s", why);
    g_eyeViewOwner = nullptr;
    g_eyeViewType = -1;
}

// Two views of our own with the game view's ViewType and owner pipeline: MoonRenderPipelineView(type, owner)
static bool EnsureEyeViews(Il2CppObject* gameView) {
    if (!g_u.mViewCtor || !g_u.fViewType || !g_u.fViewOwner) return false;
    Il2CppObject* owner = GetRefField(gameView, g_u.fViewOwner);
    int type = GetValField<int32_t>(gameView, g_u.fViewType);
    if (g_eyeView[0] && g_eyeView[1] && owner == g_eyeViewOwner && type == g_eyeViewType) return true;
    if (g_eyeView[0] || g_eyeView[1]) DropEyeViews("the game's pipeline or view type changed");
    if (!owner) return false;
    for (int i = 0; i < 2; i++) {
        Il2CppObject* v = g_il2cpp.object_new(g_u.cView);
        if (!v) return false;
        void* args[2] = { &type, owner };
        if (!InvokeVoid(g_u.mViewCtor, v, args)) { rlog::Write("EYES view constructor threw (type %d)", type); return false; }
        g_eyeView[i] = v;
        g_eyeViewGc[i] = g_il2cpp.gchandle_new(v, false);
    }
    g_eyeViewOwner = owner;
    g_eyeViewType = type;
    rlog::Write("EYES two eye views made (view type %d, owner %p)", type, owner);
    return true;
}

static void SyncConfigToRuntime() {
    VrConfig c;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
    g_xr.UpdateConfig(c);
    g_menu.UpdateConfig(c);
}

static void ApplyPacingSettings() {
    if (g_u.mQualSetVSync) { int v = 0; void* a[1] = { &v }; InvokeVoid(g_u.mQualSetVSync, nullptr, a); }
    if (g_u.mAppSetTargetFps) { int fps = -1; void* a[1] = { &fps }; InvokeVoid(g_u.mAppSetTargetFps, nullptr, a); }
    if (!g_appliedPacingOnce) { g_appliedPacingOnce = true; rlog::Write("PACING Unity vSyncCount=0, targetFrameRate=-1 (headset owns pacing)"); }
}

template <typename F> static void EditCfg(F&& f) {
    { std::lock_guard<std::mutex> lk(g_cfgMtx); f(g_cfg); }
    SyncConfigToRuntime();
}

// ---- CBSCAN (run 8): the camera data lives in constant buffers. While a scan runs, every buffer the game uploads (Map/Unmap,
// UpdateSubresource) is searched for the CENTRE camera position (never valid while we draw eyes: we move the camera per eye)
// and, as a control, for each EYE position. Unity uploads on its render thread, so positions of the last few frames are used.
struct CamSample { float c[3], e0[3], e1[3]; };
std::mutex g_cbMtx;
CamSample g_camHist[4]; int g_camHistN = 0;
std::atomic<int> g_cbScan{0};          // >0 = scanning (stops at g_cbScanEnd)
DWORD g_cbDumpAt = 0;
std::atomic<uint64_t> g_cbUploads{0}, g_cbHitCentre{0}, g_cbHitEye{0};
int g_cbLogLeft = 0;
struct MapRec { void* res; UINT sub; void* data; UINT size; };
thread_local MapRec t_maps[8]; thread_local int t_nmaps = 0;
static int FindTriple(const float* f, size_t n, const float* p) {
    for (size_t i = 0; i + 2 < n; i++)
        if (fabsf(f[i] - p[0]) < 0.002f && fabsf(f[i + 1] - p[1]) < 0.002f && fabsf(f[i + 2] - p[2]) < 0.002f) return (int)i;
    return -1;
}
std::atomic<DWORD> g_cbScanEnd{0};
struct CbSizeStat { UINT bytes; int centre, eye; };
CbSizeStat g_cbStats[24]; int g_cbStatN = 0;
static void CbStat(UINT bytes, bool centre, bool eye) {
    for (int i = 0; i < g_cbStatN; i++) if (g_cbStats[i].bytes == bytes) { g_cbStats[i].centre += centre; g_cbStats[i].eye += eye; return; }
    if (g_cbStatN < 24) g_cbStats[g_cbStatN++] = { bytes, (int)centre, (int)eye };
}
static void ScanUpload(const void* data, UINT bytes, const char* how) {
    // bounded (run 8: scanning every upload with 4 positions froze the game at 0.3 fps): small buffers, wall-clock window
    if (!data || bytes < 12 || bytes > 16384) return;
    if (GetTickCount() > g_cbScanEnd.load()) { g_cbScan.store(0); return; }
    g_cbUploads.fetch_add(1);
    const float* f = (const float*)data; size_t n = bytes / 4;
    std::lock_guard<std::mutex> lk(g_cbMtx);
    for (int h = 0; h < (g_camHistN < 2 ? g_camHistN : 2); h++) {
        int ic = FindTriple(f, n, g_camHist[h].c);
        int i0 = FindTriple(f, n, g_camHist[h].e0), i1 = FindTriple(f, n, g_camHist[h].e1);
        if (i0 >= 0 || i1 >= 0) g_cbHitEye.fetch_add(1);
        if (ic >= 0 || i0 >= 0 || i1 >= 0) CbStat(bytes, ic >= 0, i0 >= 0 || i1 >= 0);
        if (ic >= 0) {
            g_cbHitCentre.fetch_add(1);
            if (g_cbLogLeft > 0) {
                g_cbLogLeft--;
                char ctx[256]; int o = 0;
                for (int k = (ic >= 4 ? ic - 4 : 0); k < ic + 8 && k < (int)n; k++) o += snprintf(ctx + o, sizeof(ctx) - o, " %.3f", f[k]);
                rlog::Write("CBSCAN CENTRE camera pos in a %s upload of %u bytes at float %d (eye pos also there: %d/%d) ctx:%s", how, bytes, ic, i0, i1, ctx);
            }
            break;
        }
    }
}
using fn_Map = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
using fn_Unmap = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);
using fn_UpdSub = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
fn_Map orig_Map = nullptr; fn_Unmap orig_Unmap = nullptr; fn_UpdSub orig_UpdSub = nullptr;
static HRESULT STDMETHODCALLTYPE Hook_Map(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, D3D11_MAP t, UINT fl, D3D11_MAPPED_SUBRESOURCE* m) {
    HRESULT hr = orig_Map(c, r, sub, t, fl, m);
    if (g_cbScan.load() > 0 && SUCCEEDED(hr) && m && (t == D3D11_MAP_WRITE_DISCARD || t == D3D11_MAP_WRITE_NO_OVERWRITE || t == D3D11_MAP_WRITE)) {
        D3D11_RESOURCE_DIMENSION d; r->GetType(&d);
        if (d == D3D11_RESOURCE_DIMENSION_BUFFER && t_nmaps < 8) {
            D3D11_BUFFER_DESC bd{}; static_cast<ID3D11Buffer*>(r)->GetDesc(&bd);
            t_maps[t_nmaps++] = { r, sub, m->pData, bd.ByteWidth };
        }
    }
    return hr;
}
static void STDMETHODCALLTYPE Hook_Unmap(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub) {
    for (int i = t_nmaps - 1; i >= 0; i--) if (t_maps[i].res == r && t_maps[i].sub == sub) {
        ScanUpload(t_maps[i].data, t_maps[i].size, "Map");
        t_maps[i] = t_maps[--t_nmaps];
        break;
    }
    orig_Unmap(c, r, sub);
}
static void STDMETHODCALLTYPE Hook_UpdSub(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp, UINT dp) {
    if (g_cbScan.load() > 0 && data) {
        D3D11_RESOURCE_DIMENSION d; r->GetType(&d);
        if (d == D3D11_RESOURCE_DIMENSION_BUFFER) {
            D3D11_BUFFER_DESC bd{}; static_cast<ID3D11Buffer*>(r)->GetDesc(&bd);
            UINT bytes = box ? (box->right - box->left) : bd.ByteWidth;
            ScanUpload(data, bytes, "UpdateSubresource");
        }
    }
    orig_UpdSub(c, r, sub, box, data, rp, dp);
}
static void HookContextUploads(ID3D11DeviceContext* ctx) {
    void** vt = *reinterpret_cast<void***>(ctx);
    MH_STATUS a = MH_CreateHook(vt[14], (void*)&Hook_Map, (void**)&orig_Map); if (a == MH_OK) a = MH_EnableHook(vt[14]);
    MH_STATUS b = MH_CreateHook(vt[15], (void*)&Hook_Unmap, (void**)&orig_Unmap); if (b == MH_OK) b = MH_EnableHook(vt[15]);
    MH_STATUS u = MH_CreateHook(vt[48], (void*)&Hook_UpdSub, (void**)&orig_UpdSub); if (u == MH_OK) u = MH_EnableHook(vt[48]);
    rlog::Write("CBSCAN hooks Map=%d Unmap=%d UpdateSubresource=%d", (int)a, (int)b, (int)u);
}

// ---- TRACE (run 7b grounding fault): record every global vector / matrix the game sets during one gameplay frame,
// tagged with where we are (-1 outside our eye renders, 0 left eye, 1 right eye, 2 HUD view), and name them via PropertyToID.
struct TraceRec { int where; int id; int kind; float v[16]; };
std::mutex g_traceMtx;
std::vector<TraceRec> g_trace;
std::atomic<int> g_traceState{0};     // 0 idle, 1 armed (start at next game view), 2 recording this frame, 3 dump
int g_traceWhere = -1;
DWORD g_traceArmTick = 0;
const MethodInfo* g_mPropToId = nullptr;
static void TraceAdd(int id, int kind, const float* v, int n) {
    if (g_traceState.load() != 2) return;
    std::lock_guard<std::mutex> lk(g_traceMtx);
    if (g_trace.size() >= 6000) return;
    TraceRec r{ g_traceWhere, id, kind, {} };
    memcpy(r.v, v, n * sizeof(float));
    g_trace.push_back(r);
}
using fn_SGV = void (*)(int id, void* v, const MethodInfo* m);
using fn_SGM = void (*)(int id, void* v, const MethodInfo* m);
using fn_CSGV = void (*)(Il2CppObject* self, int id, void* v, const MethodInfo* m);
using fn_CSGM = void (*)(Il2CppObject* self, int id, void* v, const MethodInfo* m);
fn_SGV orig_SGV = nullptr; fn_SGM orig_SGM = nullptr; fn_CSGV orig_CSGV = nullptr; fn_CSGM orig_CSGM = nullptr;
static void Hook_SGV(int id, void* v, const MethodInfo* m) { if (v) TraceAdd(id, 0, (const float*)v, 4); orig_SGV(id, v, m); }
static void Hook_SGM(int id, void* v, const MethodInfo* m) { if (v) TraceAdd(id, 1, (const float*)v, 16); orig_SGM(id, v, m); }
static void Hook_CSGV(Il2CppObject* s, int id, void* v, const MethodInfo* m) { if (v) TraceAdd(id, 2, (const float*)v, 4); orig_CSGV(s, id, v, m); }
static void Hook_CSGM(Il2CppObject* s, int id, void* v, const MethodInfo* m) { if (v) TraceAdd(id, 3, (const float*)v, 16); orig_CSGM(s, id, v, m); }

static void TraceDump(const Vec3& camPos) {
    std::vector<TraceRec> recs;
    { std::lock_guard<std::mutex> lk(g_traceMtx); recs.swap(g_trace); }
    // id -> name
    std::vector<std::pair<int, std::string>> names;
    std::ifstream nf(g_modDir + "\\trace_names.txt");
    std::string nm;
    while (std::getline(nf, nm)) {
        while (!nm.empty() && (nm.back() == '\r' || nm.back() == ' ')) nm.pop_back();
        if (nm.empty() || !g_mPropToId) continue;
        Il2CppString* s = g_il2cpp.string_new(nm.c_str());
        void* a[1] = { s }; int id = 0;
        if (InvokeRetValue(g_mPropToId, nullptr, a, id)) names.push_back({ id, nm });
    }
    auto nameOf = [&](int id) { for (auto& p : names) if (p.first == id) return p.second; return std::string("#") + std::to_string(id); };
    std::string path = g_modDir + "\\trace_globals.txt";
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return;
    fprintf(f, "camera (centre) pos = %.3f %.3f %.3f ; where: -1 outside eyes, 0 left eye, 1 right eye, 2 HUD ; kind: 0 Shader.Vec 1 Shader.Mat 2 Cmd.Vec 3 Cmd.Mat\r\n", camPos.x, camPos.y, camPos.z);
    int suspects = 0;
    for (auto& r : recs) {
        int n = (r.kind & 1) ? 16 : 4;
        fprintf(f, "%2d %d %-40s", r.where, r.kind, nameOf(r.id).c_str());
        for (int i = 0; i < n; i++) fprintf(f, " %.4f", r.v[i]);
        // a vector that equals the CENTRE camera position while an eye is rendering = set once for both eyes
        bool centre = (n == 4 && r.where >= 0 && r.where <= 1 && fabsf(r.v[0] - camPos.x) < 0.01f && fabsf(r.v[1] - camPos.y) < 0.01f && fabsf(r.v[2] - camPos.z) < 0.01f);
        if (centre) { fprintf(f, "   <== CENTRE CAMERA POS inside an eye"); suspects++; }
        fprintf(f, "\r\n");
    }
    fclose(f);
    int counts[4] = {};
    for (auto& r : recs) if (r.where >= -1 && r.where <= 2) counts[r.where + 1]++;
    rlog::Write("TRACE done: %zu globals (outside %d, left %d, right %d, HUD %d), %zu names known, %d centre-camera values inside an eye -> NrtwVR\\trace_globals.txt",
                recs.size(), counts[0], counts[1], counts[2], counts[3], names.size(), suspects);
}

static Il2CppClass* Core(const char* ns, const char* name) { return g_il2cpp.FindClass("UnityEngine.CoreModule.dll", ns, name); }
#include "probe.hpp"

#include "gputrace.hpp"
extern std::atomic<bool> g_cloudSync;
#include "menupage.hpp"
#include "hudsheet.hpp"
#include "smooth.hpp"
#include "gamefx.hpp"
#include "gamefx_live.hpp"
static void SyncCloudShadows(Il2CppObject* from, Il2CppObject* to);
#include "rebuild_live.hpp"
#include "worldhud.hpp"
#include "hudmask.hpp"
#include "menupage_live.hpp"
#include "cheesehud.hpp"
#include "loadhold_live.hpp"
static void CheckCommands() {
    if (GetFileAttributesA(g_cmdPath.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    std::ifstream ifs(g_cmdPath);
    if (!ifs.is_open()) return;
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    ifs.close();
    DeleteFileA(g_cmdPath.c_str());

    for (const auto& cmd : lines) {
        rlog::Write("CMD: %s", cmd.c_str());
        auto arg = [&](size_t n) { return cmd.size() > n ? cmd.c_str() + n : ""; };
        if (cmd == "probe") { g_wantProbe.store(true); g_wantCamLog.store(true); }
        else if (cmd == "recenter") g_xr.RequestRecenter();
        else if (cmd == "menu") g_menu.SetOpen(!g_menu.IsOpen());
        else if (cmd == "vr 0") g_vrEnabled.store(false);
        else if (cmd == "vr 1") g_vrEnabled.store(true);
        else if (cmd == "stereo 0") g_stereoOff.store(true);
        else if (cmd == "stereo 1") g_stereoOff.store(false);
        else if (cmd.rfind("copyvia ", 0) == 0) { int r = atoi(arg(8)); g_copyRoute.store(r); g_routeSince.store(g_vrPairs); g_routeAutoSwitches.store(99); rlog::Write("SWITCH copy route = %d (0 Present, 1 plugin/context, 2 plugin/Graphics); auto fallback off", r); }
        else if (cmd.rfind("capture ", 0) == 0) { int m = atoi(arg(8)); EditCfg([&](VrConfig& c) { c.captureMode = m; }); rlog::Write("SWITCH capture mode = %d", m); }
        else if (cmd.rfind("campos ", 0) == 0) { bool on = atoi(arg(7)) != 0; EditCfg([&](VrConfig& c) { c.camPosShift = on; }); rlog::Write("SWITCH campos = %d", on); }
        else if (cmd.rfind("eyeviews ", 0) == 0) { bool on = atoi(arg(9)) != 0; EditCfg([&](VrConfig& c) { c.eyeViews = on; }); if (!on) g_wantViewReset.store(true); rlog::Write("SWITCH eyeviews = %d", on); }
        else if (cmd == "offaxis 0") { g_offAxisProj.store(false); rlog::Write("SWITCH off-axis done in 2D at the headset (game projection untouched)"); }
        else if (cmd == "offaxis 1") { g_offAxisProj.store(true); rlog::Write("SWITCH off-axis via camera.projectionMatrix (old)"); }
        else if (cmd == "curved 0") { g_curvedOff.store(true); rlog::Write("SWITCH curved world OFF in the eyes"); }
        else if (cmd == "curved 1") { g_curvedOff.store(false); rlog::Write("SWITCH curved world ON (game default)"); }
        else if (cmd == "curvedfix 0") { g_curvedFix.store(false); g_curvedLogLeft = 2; rlog::Write("SWITCH curved projection fix OFF"); }
        else if (cmd == "curvedfix 1") { g_curvedFix.store(true); g_curvedLogLeft = 2; rlog::Write("SWITCH curved projection fix ON"); }
        else if (cmd.rfind("hudmode ", 0) == 0) { int m = atoi(arg(8)); EditCfg([&](VrConfig& c) { c.hudMode = m; }); g_hudFailures = 0; rlog::Write("SWITCH HUD mode %d (0 in picture, 1 own panel, 2 hidden)", m); }
        else if (cmd.rfind("hudsize ", 0) == 0) { float s = (float)atof(arg(8)); EditCfg([&](VrConfig& c) { c.hudScale = s; }); }
        else if (cmd.rfind("pausespeed ", 0) == 0) { g_pauseSpeed.store(fminf(fmaxf((float)atof(arg(11)), 0.0f), 1.0f)); rlog::Write("SWITCH game speed while paused %.4f", g_pauseSpeed.load()); }
        else if (cmd == "markers 0" || cmd == "markers 1") { const int on = cmd[8] - '0'; EditCfg([&](VrConfig& c) { c.hudWorld = on; }); rlog::Write("SWITCH prompts and markers %s", on ? "at their object's depth" : "on the glass"); }
        else if (cmd.rfind("markpull ", 0) == 0) { float s = fminf(fmaxf((float)atof(arg(9)), 0.0f), 0.5f); EditCfg([&](VrConfig& c) { c.hudPull = s; }); rlog::Write("SWITCH markers pulled %.2f of the way", s); }
        else if (cmd == "smooth 0" || cmd == "smooth 1") { const bool on = cmd[7] == '1'; sm::on.store(on); g_xr.SetHold(on ? -1 : 0); rlog::Write("SWITCH motion on the headset's clock %s", on ? "ON" : "off (as before)"); }
        else if (cmd.rfind("hold ", 0) == 0) { g_xr.SetHold(atoi(arg(5))); rlog::Write("SWITCH hold %d", atoi(arg(5))); }
        else if (cmd.rfind("menulook ", 0) == 0) { g_xr.SetMenuLook(atoi(arg(9)) != 0); rlog::Write("SWITCH panel opens where you face: %d", atoi(arg(9))); }
        else if (cmd.rfind("moment ", 0) == 0) { sm::moment.store(atoi(arg(7)) != 0); rlog::Write("SWITCH pictures shown at the moment they show: %d", sm::moment.load()); }
        else if (cmd.rfind("fpslock ", 0) == 0) { int n = atoi(arg(8)); sm::step.store(n < 1 ? 1 : n > 3 ? 3 : n); rlog::Write("SWITCH one picture every %d headset ticks", sm::step.load()); }
        else if (cmd.rfind("cushion ", 0) == 0) { const int n = atoi(arg(8)); sm::cushion.store(n < 0 ? 0 : n > 3 ? 3 : n); rlog::Write("SWITCH cushion %d ticks", sm::cushion.load()); }
        else if (cmd == "simclock 0" || cmd == "simclock 1") { sm::simClock.store(cmd[9] - '0'); rlog::Write("SWITCH steady simulation clock %d", sm::simClock.load()); }
        else if (cmd == "lead 0" || cmd == "lead 1" || cmd == "lead 2") { sm::lead.store(cmd[5] - '0'); rlog::Write("SWITCH camera target moved on for missed ticks %d (2 = automatic)", sm::lead.load()); }
        else if (cmd == "cores 0" || cmd == "cores 1" || cmd == "cores 2") sm::Cores(cmd[6] - '0');
        else if (cmd == "donecheck 0" || cmd == "donecheck 1") { g_xr.SetDoneCheck(cmd[10] == '1'); rlog::Write("SWITCH only finished pictures: %s", cmd[10] == '1' ? "ON" : "off (as before)"); }
        else if (cmd == "motiontest") sm::testWanted.store(true);
        else if (cmd == "motiondump") sm::Dump();
        else if (cmd == "markcheck") g_markCheck.store(true);
        else if (cmd.rfind("hudfwd ", 0) == 0) { float s = (float)atof(arg(7)); EditCfg([&](VrConfig& c) { c.hudForward = s; }); }
        else if (cmd.rfind("ownleft ", 0) == 0) { g_ownLeft.store(atoi(arg(8)) != 0); rlog::Write("SWITCH left eye through the game's own view = %d", (int)g_ownLeft.load()); }
        else if (cmd.rfind("overscan ", 0) == 0) { g_overscan.store(fminf(fmaxf((float)atof(arg(9)), 1.0f), 1.5f)); rlog::Write("SWITCH overscan %.2f", g_overscan.load()); }
        else if (cmd.rfind("cloudsync ", 0) == 0) { g_cloudSync.store(atoi(arg(10)) != 0); rlog::Write("SWITCH cloud sync = %d", (int)g_cloudSync.load()); }
        else if (cmd == "gputrace") gt::state = 1;
        else if (cmd.rfind("hudfit ", 0) == 0) { hs::fit.store(atoi(arg(7)) != 0); ch::SlotFit::fit.store(hs::fit.load()); rlog::Write("SWITCH HUD viewport fit %d", hs::fit.load()); }
        else if (cmd == "menu3d 0" || cmd == "menu3d 1") { const bool on = cmd[7] == '1'; pgl::Reset(); EditCfg([&](VrConfig& c) { c.menuWorld3D = on; }); rlog::Write("SWITCH world behind menus: %s", on ? "3D" : "flat"); }
        else if (cmd == "menusolid 0" || cmd == "menusolid 1") { pg::solid.store(cmd[10] == '1'); rlog::Write("SWITCH solid 3D characters on pages: %s", pg::solid.load() ? "ON" : "off"); }
        else if (cmd == "loadhold 0" || cmd == "loadhold 1") { ldl::on.store(cmd[9] == '1'); rlog::Write("SWITCH loading straight into the game: %s", ldl::on.load() ? "ON" : "off (as before)"); }
        else if (cmd == "hudmask 0" || cmd == "hudmask 1") { hm::on.store(cmd[8] == '1'); rlog::Write("SWITCH masked HUD pieces: %s", hm::on.load() ? "fixed" : "as before"); }
        else if (cmd == "hudcheck") g_hudSelfCheck.store(true);
        else if (cmd == "trace") { g_traceState.store(1); rlog::Write("TRACE armed (records the next whole gameplay frame)"); }
        else if (cmd.rfind("flip ", 0) == 0) { int fl = atoi(arg(5)); EditCfg([&](VrConfig& c) { c.flipPicture = fl; }); rlog::Write("SWITCH flip = %d (1 upside-down fix, 2 mirror, 3 both, 0 none)", fl); }
        else if (cmd.rfind("mirror ", 0) == 0) { int m = atoi(arg(7)); EditCfg([&](VrConfig& c) { c.mirror = m; }); rlog::Write("SWITCH mirror = %d", m); }
        else if (cmd.rfind("focus ", 0) == 0) { float f = (float)atof(arg(6)); EditCfg([&](VrConfig& c) { c.focusDist = f; }); rlog::Write("SWITCH focus = %.2f (0 = auto)", f); }
        else if (cmd.rfind("worldscale ", 0) == 0) { float f = fmaxf(0.2f, (float)atof(arg(11))); EditCfg([&](VrConfig& c) { c.worldScale = f; }); }
        else if (cmd.rfind("sharpen ", 0) == 0) { float f = (float)atof(arg(8)); EditCfg([&](VrConfig& c) { c.sharpen = f; }); }
        else if (cmd.rfind("res ", 0) == 0) { float f = (float)atof(arg(4)); EditCfg([&](VrConfig& c) { c.resScale = f; }); }
        else if (cmd.rfind("surround ", 0) == 0) { int s = atoi(arg(9)); EditCfg([&](VrConfig& c) { c.surround = s; }); }
        else if (cmd == "layer 0" || cmd == "layer 1") { int pm = (cmd[6] == '0') ? 2 : 1; EditCfg([&](VrConfig& c) { c.pictureMode = pm; }); }
        else if (cmd.rfind("stage ", 0) == 0) {
            float w = 3.0f, d = 2.2f;
            std::istringstream iss(cmd.substr(6)); iss >> w >> d;
            EditCfg([&](VrConfig& c) { c.stageWidth = w; c.stageDistance = d; });
        }
        else if (cmd == "fx") fx::Log("asked");
        else if (cmd.rfind("upscale ", 0) == 0) { int n = atoi(arg(8)); EditCfg([&](VrConfig& c) { c.upscale = n; }); }
        else if (cmd == "blur 0" || cmd == "blur 1") { const bool on = cmd[5] == '1'; EditCfg([&](VrConfig& c) { c.motionBlur = on; }); }
        else if (cmd == "dof 0" || cmd == "dof 1") { const bool on = cmd[4] == '1'; EditCfg([&](VrConfig& c) { c.depthBlur = on; }); }
        else if (cmd == "refl 0" || cmd == "refl 1") { const bool on = cmd[5] == '1'; EditCfg([&](VrConfig& c) { c.reflections = on; }); }
        else if (cmd == "fog 0" || cmd == "fog 1") { const bool on = cmd[4] == '1'; EditCfg([&](VrConfig& c) { c.fogLight = on; }); }
        else if (cmd == "bounce 0" || cmd == "bounce 1") { const bool on = cmd[7] == '1'; EditCfg([&](VrConfig& c) { c.bounceLight = on; }); }
        else if (cmd.rfind("shake ", 0) == 0) { float s = fminf(fmaxf((float)atof(arg(6)), 0.0f), 1.0f); EditCfg([&](VrConfig& c) { c.cameraShake = s; }); }
        else if (cmd.rfind("camdist ", 0) == 0) { float s = fminf(fmaxf((float)atof(arg(8)), 0.6f), 1.6f); EditCfg([&](VrConfig& c) { c.cameraDist = s; }); }
        else if (cmd.rfind("stageheight ", 0) == 0) { float s = fminf(fmaxf((float)atof(arg(12)), -1.5f), 1.5f); EditCfg([&](VrConfig& c) { c.stageHeight = s; }); }
        else if (cmd == "stereo rebuild" || cmd == "stereo both") { const int w = cmd == "stereo rebuild"; EditCfg([&](VrConfig& c) { c.stereoWay = w; }); rlog::Write("SWITCH 3D made by: %s", w ? "Stereo Rebuild" : "both eyes drawn"); }
        else if (cmd == "repeat 0" || cmd == "repeat 1") { const bool on = cmd[7] == '1'; EditCfg([&](VrConfig& c) { c.repeatPictures = on; }); rlog::Write("SWITCH repeat pictures: %s", on ? "ON" : "off"); }
        else if (cmd.rfind("rebuild ", 0) == 0) rbl::Command(arg(8));
        else if (cmd == "views reset") g_wantViewReset.store(true);
        else if (cmd.rfind("dumpclass ", 0) == 0) DumpClass(arg(10));
        else if (cmd.rfind("findclass ", 0) == 0) FindClasses(arg(10));
        else if (cmd == "xrshot") { CreateDirectoryA(g_captureDir.c_str(), nullptr); g_xr.RequestEyeDump(g_captureDir + "\\xrshot"); }
        else if (cmd == "eyecheck") { std::lock_guard<std::mutex> lk(g_diagMtx); g_diagJob = { DiagJobKind::EyeCheck, 8, 0.0f, "eyecheck" }; }
        else if (cmd.rfind("stereoshot", 0) == 0) {
            float sep = 0.064f;
            std::istringstream iss(cmd.substr(10)); iss >> sep;
            char tb[64]; snprintf(tb, sizeof(tb), "stereoshot_%.3f", sep);
            std::lock_guard<std::mutex> lk(g_diagMtx);
            g_diagJob = { DiagJobKind::Stereo, 8, sep, tb };
        }
        else if (cmd.rfind("rend", 0) == 0 || cmd.rfind("objs ", 0) == 0 || cmd.rfind("objf ", 0) == 0 || cmd.rfind("call ", 0) == 0 || cmd.rfind("canv ", 0) == 0 || cmd == "viewfields") ProbeCommand(cmd);
        else if (cmd == "testrun keys on") nrtw::testrun::set_keys(true);
        else if (cmd == "testrun keys off") nrtw::testrun::set_keys(false);
        else rlog::Write("CMD unknown: %s", cmd.c_str());
    }
}

// Glass depth at World scale 100 %. The hero stands ~13 m from the camera (audit 2026-12-23), so he is ~7.5 m away behind a
// stage at 3 m, and the nearest ground (bottom of the picture, ~9 m) is still behind the glass.
constexpr float kGlassDepth = 5.2f;

static std::atomic<int> g_testAsk{-1};   // TESTS tab -> main thread: which << 8 | value
static void TestSwitch(int which, int v) {
    if (which == 0) { sm::testWanted.store(true); rlog::Write("MOTIONTEST asked, starts when the panel closes"); }
    else if (which == 1) { sm::Way w = sm::kWays[v == 1 ? 1 : v == 2 ? 3 : 0]; w.step = sm::step.load(); w.cores = sm::cores.load(); sm::Use(w); rlog::Write("SWITCH motion: %s", w.name); }
    else if (which == 2) { sm::step.store(v == 1 ? 2 : 1); rlog::Write("SWITCH one picture every %d headset ticks", sm::step.load()); }
    else if (which == 3) sm::Cores(v);
    else if (which == 4) { g_xr.SetDoneCheck(v == 0); rlog::Write("SWITCH only finished pictures: %s", v == 0 ? "ON" : "off (as before)"); }
    else if (which == 11) { hm::on.store(v == 0); rlog::Write("SWITCH masked HUD pieces: %s", v == 0 ? "fixed" : "as before"); }
    else if (which == 21) { ldl::on.store(v == 0); rlog::Write("SWITCH loading straight into the game: %s", v == 0 ? "ON" : "off (as before)"); }
    else if (which == 13) { pg::solid.store(v == 0); rlog::Write("SWITCH solid 3D characters on pages: %s", v == 0 ? "ON" : "off"); }
    else if (which == 12) { g_hudSelfCheck.store(true); g_markCheck.store(true); }
    else if (which == 5) rbl::Command("role " + std::to_string(v));
    else if (which == 6) rbl::Command("history " + std::to_string(v == 0));
    else if (which == 7) rbl::Command("objects " + std::to_string(v == 0));
    else if (which == 8) rbl::Command("debug " + std::to_string(v));
    else if (which == 9) rbl::wantCheck.store(true);
    else if (which == 10) rbl::Command("nudge " + std::to_string(v == 0));
}
static int TestValue(int which) { return which == 21 ? (ldl::on.load() ? 0 : 1) : which == 13 ? (pg::solid.load() ? 0 : 1) : which == 11 ? (hm::on.load() ? 0 : 1) : which == 1 ? (!sm::on.load() ? 2 : sm::moment.load() ? 0 : 1) : which == 2 ? (sm::step.load() > 1 ? 1 : 0) : which == 3 ? sm::cores.load() : which == 4 ? (g_xr.DoneCheck() ? 0 : 1) : which == 5 ? rbl::role.load() : which == 6 ? !vrc_recon_history_on() : which == 7 ? !rb::objFix.load() : which == 8 ? vrc_recon_tint() : which == 10 ? !rbl::ownNudge.load() : 0; }
static void MainThreadFrameTasks() {
    g_frameCounter++;
    if (g_frameCounter % 15 == 0) CheckCommands();
    g_menu.PollInput();
    nrtw::testrun::tick();
    sm::TestTick(g_menuBlocksGame.load());
    { static bool was = false; const bool open = g_menuBlocksGame.load(); if (open && !was && sm::recs - sm::saved > 900) sm::Dump(); was = open; }   // moving frames since the last save
    if (const int t = g_testAsk.exchange(-1); t >= 0) TestSwitch(t >> 8, t & 255);
    if (g_wantMenuPauseApply.exchange(false)) {
        bool wantPause = g_menuPauseTarget.load();
        if (wantPause && !g_timeScaleHeld && g_u.mTimeGetTimeScale && g_u.mTimeSetTimeScale) {
            InvokeRetValue(g_u.mTimeGetTimeScale, nullptr, nullptr, g_savedTimeScale);
            // Never exactly 0: the game divides distance by frame time, a paused creature then logs an error every frame and after ~20 s the
            // game's own ProblemWatchDog closes the game ("Unstable environment", JJ 2026-12-24). A thousandth looks just as still.
            float slow = fminf(g_pauseSpeed.load(), g_savedTimeScale); void* a[1] = { &slow };
            InvokeVoid(g_u.mTimeSetTimeScale, nullptr, a);
            g_timeScaleHeld = true;
        } else if (!wantPause && g_timeScaleHeld && g_u.mTimeSetTimeScale) {
            void* a[1] = { &g_savedTimeScale };
            InvokeVoid(g_u.mTimeSetTimeScale, nullptr, a);
            g_timeScaleHeld = false;
        }
    }
    DWORD now = GetTickCount();
    { static int was = -1; bool half; { std::lock_guard<std::mutex> lk(g_cfgMtx); half = g_cfg.halfRate; } if (was != (int)half) { was = half; sm::step.store(half ? 2 : 1); } }
    if (g_menu.IsOpen()) {   // the panel shows its numbers live: twice a second instead of every 5 s
        static DWORD t0 = 0; static uint64_t p0 = 0, x0 = 0;
        if (now - t0 > 2000) { t0 = now; p0 = g_vrPairs; x0 = g_xr.GetStats().xrFrames; }
        else if (now - t0 >= 500) {
            const auto xn = g_xr.GetStats(); const float sent = (xn.xrFrames - x0) * 1000.0f / (now - t0); x0 = xn.xrFrames;
            g_menu.UpdateMetrics(VrLiveMetrics{ (g_vrPairs - p0) * 1000.0f / (now - t0), g_accumEyeSamples > 0 ? (float)(g_accumEyeCpuMs / g_accumEyeSamples) : 0.0f, 0.0f, g_lastFocus, g_eyeRTW, g_eyeRTH, fx::drawW, fx::drawH, sent, rbl::state }, xn);
            t0 = now; p0 = g_vrPairs;
        }
    }
    if (g_lastStatTick == 0) { g_lastStatTick = now; InvokeRetValue(g_u.mTimeGetTime, nullptr, nullptr, g_lastGameTime); return; }
    if (now - g_lastStatTick < 5000) return;
    double secs = (now - g_lastStatTick) / 1000.0;
    float t = g_lastGameTime;
    InvokeRetValue(g_u.mTimeGetTime, nullptr, nullptr, t);
    float speed = (float)((t - g_lastGameTime) / secs);
    float pairFps = (float)((g_vrPairs - g_lastStatPairs) / secs);
    float viewFps = (float)((g_gameViewRenders - g_lastStatGameViews) / secs);
    float avgCpu = g_accumEyeSamples > 0 ? (float)(g_accumEyeCpuMs / g_accumEyeSamples) : 0.0f;
    auto xs = g_xr.GetStats();
    static uint64_t xSeen = 0; const float sent5 = (float)((xs.xrFrames - xSeen) / secs); xSeen = xs.xrFrames;
    VrLiveMetrics lm{ pairFps > 0.1f ? pairFps : viewFps, avgCpu, speed, g_lastFocus, g_eyeRTW, g_eyeRTH, fx::drawW, fx::drawH, sent5, rbl::state };
    g_menu.UpdateMetrics(lm, xs);
    rlog::Write("PERF pairs=%.1f/s gameView=%.1f/s eyeCpu=%.2fms gameSpeed=%.2fx focus=%s(%.1f) eye=%dx%d xrState=%d sess=%d xrFrames=%llu sub=%llu rep=%llu fails=%llu",
                pairFps, viewFps, avgCpu, speed, g_lastFocusSrc, g_lastFocus, g_eyeRTW, g_eyeRTH, xs.state, xs.sessionState,
                (unsigned long long)xs.xrFrames, (unsigned long long)xs.submittedPairs, (unsigned long long)xs.repeatedPairs,
                (unsigned long long)g_eyeFailures);
    wh::Stat(); hm::Stat(); pgl::Stat(); sm::Stat(secs); rbl::Stat(); fx::Log("now");
    rlog::Write("COPYSTAT route=%d presents=%llu presentCopies=%llu pluginCalls=%llu queued=%zu", g_copyRoute.load(),
                (unsigned long long)g_presentCalls.load(), (unsigned long long)g_presentCopies.load(), (unsigned long long)g_pluginCalls.load(),
                [] { std::lock_guard<std::mutex> lk(g_xrCopyMtx); return g_pendingXrCopies.size(); }());
    if (xs.state == 2 && g_routeAutoSwitches.load() < 2 && g_vrPairs - g_routeSince.load() > 300 && g_presentCopies.load() + g_pluginCalls.load() == 0) {
        int nr = (g_copyRoute.load() + 1) % 3;
        g_copyRoute.store(nr); g_routeSince.store(g_vrPairs); g_routeAutoSwitches.fetch_add(1);
        rlog::Write("ROUTE no eye pair reached the copy step: switching to copy route %d by itself", nr);
    }
    if (g_vrPairs > 300 && xs.state == 2 && xs.submittedPairs == 0) {
        static int told = 0;
        if (told++ < 3) rlog::Write("SELFCHECK headset pictures: FAIL (%llu eye pairs drawn, 0 reached the headset)", (unsigned long long)g_vrPairs);
    } else if (xs.submittedPairs > 0) {
        static bool okTold = false;
        if (!okTold) { okTold = true; rlog::Write("SELFCHECK headset pictures: PASS (%llu pairs reached the headset)", (unsigned long long)xs.submittedPairs); }
    }
    g_lastStatTick = now; g_lastStatPairs = g_vrPairs; g_lastStatGameViews = g_gameViewRenders; g_lastGameTime = t;
    g_accumEyeCpuMs = 0.0; g_accumEyeSamples = 0;
}

// Queue a render-thread event (XR copy or BMP dump) for the two eye images through Graphics.ExecuteCommandBuffer.
// Runs our command buffer inside the game's render context so it executes AFTER the eye renders recorded there
// (Graphics.ExecuteCommandBuffer would run before the context is submitted = stale eye images).
static bool ExecInContext(uint64_t* ctx) {
    void* ex[1] = { g_cmd };
    bool ok = (ctx && g_u.mCtxExecCmd && g_copyRoute.load() != 2) ? InvokeVoid(g_u.mCtxExecCmd, ctx, ex) : InvokeVoid(g_u.mGfxExecCmd, nullptr, ex);
    static int fails = 0;
    if (!ok && fails++ < 5) rlog::Write("COPY executing our command buffer threw (route %d)", g_copyRoute.load());
    return ok;
}

static void QueueEyeEvent(uint64_t* ctx, int eventId, const std::string& tag, bool anaglyph) {
    if (!g_cmd || !g_u.mCmdIssuePlugin) return;
    void* p0 = GetNativeTexPtr(g_eyeRT[0]);
    void* p1 = GetNativeTexPtr(g_eyeRT[1]);
    ID3D11Texture2D *t0 = nullptr, *t1 = nullptr;
    if (p0) reinterpret_cast<IUnknown*>(p0)->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t0);
    if (p1) reinterpret_cast<IUnknown*>(p1)->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t1);
    if (!t0 || !t1) {
        static int miss = 0;
        if (miss++ < 10) rlog::Write("EYES eye images have no D3D11 texture (p0=%p p1=%p) - is the game on D3D11?", p0, p1);
        if (t0) t0->Release();
        if (t1) t1->Release();
        return;
    }
    if (eventId == kEventSubmitXr) {
        std::lock_guard<std::mutex> lk(g_xrCopyMtx);
        PendingXrCopy pc{ {t0, t1}, g_currentRenderPose, nullptr };
        if (g_hudThisFrame && g_hudRT && (g_hudPanelOk.load() || g_hudSelfCheck.load())) {
            if (void* hp = GetNativeTexPtr(g_hudRT)) reinterpret_cast<IUnknown*>(hp)->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pc.hud);
        }
        if (rbl::haveJob) pc.job = rbl::job;
        pc.page = g_pageThisFrame; pc.load = g_loadThisFrame;
        g_pendingXrCopies.push_back(pc);
        while (g_pendingXrCopies.size() > 4) {   // nobody consuming (route not running): drop the oldest
            ReleaseCopy(g_pendingXrCopies.front());
            g_pendingXrCopies.erase(g_pendingXrCopies.begin());
        }
    } else { std::lock_guard<std::mutex> lk(g_dumpMtx); g_pendingDumps.push_back({ {t0, t1}, tag, anaglyph }); }
    if (g_copyRoute.load() == 0) return;   // the Present hook copies (render thread, after this frame's GPU work was queued)
    InvokeVoid(g_u.mCmdClear, g_cmd, nullptr);
    void* cb = (void*)&RenderThreadCallback;
    void* noData = nullptr;
    void* evArgs[3] = { &cb, &eventId, &noData };
    if (!InvokeVoid(g_u.mCmdIssuePlugin, g_cmd, evArgs)) { static int f = 0; if (f++ < 5) rlog::Write("COPY IssuePluginEventAndData threw"); }
    ExecInContext(ctx);
}

// HUD self-check: how much of the HUD sheet is see-through (needs alpha for a clean panel)
static void HudAlphaCheck(ID3D11Texture2D* tex, const char* name = "HUD") {
    ID3D11Device* dev = nullptr; tex->GetDevice(&dev); if (!dev) return;
    ID3D11DeviceContext* ctx = nullptr; dev->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = td; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
    ID3D11Texture2D* stg = nullptr;
    if (ctx && SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &stg))) {
        ctx->CopyResource(stg, tex);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
            size_t a0 = 0, aMid = 0, a255 = 0, n = (size_t)td.Width * td.Height;
            std::vector<uint8_t> rgb(n * 3), al(n * 3);
            for (UINT y = 0; y < td.Height; y++) {
                const uint8_t* s = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                for (UINT x = 0; x < td.Width; x++) {
                    uint8_t a = s[x * 4 + 3];
                    if (a == 0) a0++; else if (a == 255) a255++; else aMid++;
                    size_t i = ((size_t)y * td.Width + x) * 3;
                    rgb[i] = s[x * 4]; rgb[i + 1] = s[x * 4 + 1]; rgb[i + 2] = s[x * 4 + 2];
                    al[i] = al[i + 1] = al[i + 2] = a;
                }
            }
            ctx->Unmap(stg, 0);
            WriteBmp24(g_captureDir + "\\" + name + "_sheet_rgb.bmp", td.Width, td.Height, rgb);
            WriteBmp24(g_captureDir + "\\" + name + "_sheet_alpha.bmp", td.Width, td.Height, al);
            const double clear = 100.0 * a0 / (double)n;
            rlog::Write("SELFCHECK %s sheet %ux%u: %.1f%% see-through, %.1f%% partly, %.1f%% solid -> %s", name, td.Width, td.Height,
                        clear, 100.0 * aMid / (double)n, 100.0 * a255 / (double)n,
                        clear > 40.0 ? "PASS (transparent background)" : "mostly covered (a full-screen menu, or a loading screen)");
        }
        stg->Release();
    }
    if (ctx) ctx->Release();
    dev->Release();
}

// ---- Present hook route (route 0): Unity's render thread presents frame N after queuing frame N's GPU work, and the main
// thread queued frame N's pair before that, so the OLDEST queued pair belongs to this Present. Dumps ride along.
using fn_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using fn_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
fn_Present orig_Present = nullptr;
fn_Present1 orig_Present1 = nullptr;
thread_local bool t_inPresent = false;

static void OnGamePresent(IDXGISwapChain* sc) {
    if (t_inPresent) return;
    g_presentCalls.fetch_add(1);
    if (gt::state.load()) { ID3D11Device* d = nullptr; if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&d))) { gt::OnPresent(d); d->Release(); } }
    if (g_copyRoute.load() != 0) return;
    PendingXrCopy one{};
    bool have = false;
    {
        std::lock_guard<std::mutex> lk(g_xrCopyMtx);
        if (!g_pendingXrCopies.empty()) { one = g_pendingXrCopies.front(); g_pendingXrCopies.erase(g_pendingXrCopies.begin()); have = true; }
    }
    if (have) {
        // only the game's own swapchain: same device as the eye images
        ID3D11Device* scDev = nullptr; ID3D11Device* texDev = nullptr;
        sc->GetDevice(__uuidof(ID3D11Device), (void**)&scDev);
        one.tex[0]->GetDevice(&texDev);
        if (scDev && scDev == texDev) {
            hs::Install(texDev);   // UI size fit, needed whatever the HUD mode
            ID3D11Texture2D* sheets[XrHost::kHudSheets] = {};
            if (one.hud) {
                hs::sheet.store(one.hud, std::memory_order_relaxed);
                if (ID3D11Texture2D* own = hs::Take()) {
                    if (g_hudSelfCheck.exchange(false)) HudAlphaCheck(own);
                    sheets[0] = own;
                    const bool chk = g_markCheck.exchange(false);
                    for (int i = 1; i < hs::kSheets; i++) {
                        ID3D11Texture2D* wt = sheets[i] = hs::TakeWorld(i);
                        static int seen[hs::kSheets] = {};   // once by itself, shortly after the first piece was drawn there
                        if (wt && (chk || ++seen[i] == 30)) HudAlphaCheck(wt, i == 1 ? "prompt" : i == 2 ? "marker" : "stamina");
                    }
                }
            }
            if (one.page) {
                if (ID3D11Texture2D* own = pg::Take()) {
                    sheets[0] = own;
                    static DWORD last = 0; static int run = 0, shots = 0; const DWORD now = GetTickCount(); run = now - last > 1000 ? 0 : run + 1; last = now;
                    if (g_hudSelfCheck.exchange(false) || (run == 60 && shots++ < 3)) HudAlphaCheck(own, "page");   // about a second into the first pages
                }
            }
            bool pairOk = true;
            if (one.job.rebuild || one.job.check) {
                ID3D11DeviceContext* ic = nullptr; texDev->GetImmediateContext(&ic);
                if (!rb::Rebuild(ic, one.job, one.tex, g_captureDir)) { rb::failed++; pairOk = !one.job.rebuild; }   // never show a pair with a stale eye: the last good one stays
                if (ic) ic->Release();
            }
            if (one.load == ld::kLoading) ldl::Keep(one.tex[0]);
            if (one.load == ld::kHold && ldl::kept) {   // the world is drawn (it warms up, HUD pictures included) but not shown yet
                if (sheets[0]) { D3D11_TEXTURE2D_DESC q; sheets[0]->GetDesc(&q); g_xr.PrepareHud((int)q.Width, (int)q.Height, one.page); }
                for (auto& u : one.pose.uvx) { u[0] = u[2] = 1.0f; u[1] = u[3] = 0.0f; }
                ID3D11Texture2D* none[XrHost::kHudSheets] = {};
                g_xr.CopyHudFromGameRenderThread(none, false);
                g_xr.CopyFromGameRenderThread(ldl::kept, ldl::kept, one.pose);
            } else if (pairOk) {
                g_xr.CopyHudFromGameRenderThread(sheets, one.page);
                g_xr.CopyFromGameRenderThread(one.tex[0], one.tex[1], one.pose);
            }
            if (g_presentCopies.fetch_add(1) == 0) rlog::Write("COPY first eye pair copied at the game's Present (render thread %lu)", GetCurrentThreadId());
        } else {
            static int miss = 0;
            if (miss++ < 5) rlog::Write("COPY Present on another device (swapchain dev %p, eye dev %p) - skipped", scDev, texDev);
        }
        if (scDev) scDev->Release();
        if (texDev) texDev->Release();
        ReleaseCopy(one);
    }
    std::vector<PendingDump> jobs;
    { std::lock_guard<std::mutex> lk(g_dumpMtx); jobs.swap(g_pendingDumps); }
    if (!jobs.empty()) {
        { std::lock_guard<std::mutex> lk(g_dumpMtx); g_pendingDumps.swap(jobs); }   // hand them to the shared dump code below
        RenderThreadWork(kEventDumpEyes);
    }
}
static HRESULT STDMETHODCALLTYPE Hook_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!(flags & DXGI_PRESENT_TEST)) OnGamePresent(sc);
    t_inPresent = true; HRESULT hr = orig_Present(sc, sync, flags); t_inPresent = false;
    return hr;
}
static HRESULT STDMETHODCALLTYPE Hook_Present1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* pp) {
    if (!(flags & DXGI_PRESENT_TEST)) OnGamePresent(sc);
    t_inPresent = true; HRESULT hr = orig_Present1(sc, sync, flags, pp); t_inPresent = false;
    return hr;
}
// Read the DXGI swapchain vtable from a throw-away device + swapchain on a hidden window (no geo-11 in this game).
static void HookDxgiPresent() {
    WNDCLASSA wc{}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "NrtwVRDummy";
    RegisterClassA(&wc);
    HWND hw = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPED, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1; sd.BufferDesc.Width = 64; sd.BufferDesc.Height = 64; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hw; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (SUCCEEDED(hr) && sc) {
        void** vt = *reinterpret_cast<void***>(sc);
        MH_STATUS s0 = MH_CreateHook(vt[8], (void*)&Hook_Present, (void**)&orig_Present);
        if (s0 == MH_OK) s0 = MH_EnableHook(vt[8]);
        MH_STATUS s1 = MH_UNKNOWN;
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1) {
            void** vt1 = *reinterpret_cast<void***>(sc1);
            s1 = MH_CreateHook(vt1[22], (void*)&Hook_Present1, (void**)&orig_Present1);
            if (s1 == MH_OK) s1 = MH_EnableHook(vt1[22]);
            sc1->Release();
        }
        rlog::Write("HOOK IDXGISwapChain::Present status=%d, Present1 status=%d", (int)s0, (int)s1);
        if (ctx) HookContextUploads(ctx);
    } else {
        rlog::Write("HOOK IDXGISwapChain::Present could NOT be hooked (dummy swapchain hr=0x%08lx)", (unsigned long)hr);
    }
    if (ctx) ctx->Release();
    if (sc) sc->Release();
    if (dev) dev->Release();
    if (hw) DestroyWindow(hw);
}

// Blit a source texture into eye image `eye` (capture mode 1: the view's own output after its Render).
static bool BlitIntoEye(uint64_t* ctx, Il2CppObject* src, int eye) {
    if (!src || !IsUnityObjAlive(src) || !g_cmd || !g_u.mCmdBlitTex) return false;
    InvokeVoid(g_u.mCmdClear, g_cmd, nullptr);
    void* args[2] = { src, g_eyeRtidBytes[eye].data() };
    if (!InvokeVoid(g_u.mCmdBlitTex, g_cmd, args)) return false;
    return ExecInContext(ctx);
}

using fn_ViewRenderFwd = void (*)(Il2CppObject*, uint64_t, Il2CppObject*, Il2CppObject*, const MethodInfo*);
// ---- HUD sheet: UI camera rendered once into a transparent texture by a third view of ours ----
static bool EnsureHudRT(int w, int h) {
    if (g_hudRT && IsUnityObjAlive(g_hudRT) && g_hudRTW == w && g_hudRTH == h && GetNativeTexPtr(g_hudRT)) return true;
    if (g_hudRT && IsUnityObjAlive(g_hudRT)) { InvokeVoid(g_u.mRtRelease, g_hudRT, nullptr); void* d[1] = { g_hudRT }; InvokeVoid(g_u.mObjDestroy, nullptr, d); }
    if (g_hudRTGc) { g_il2cpp.gchandle_free(g_hudRTGc); g_hudRTGc = 0; }
    g_hudRT = nullptr;
    Il2CppObject* rt = g_il2cpp.object_new(g_u.cRenderTexture);
    int depth = 24;
    void* args[3] = { &w, &h, &depth };
    if (!rt || !InvokeVoid(g_u.mRtCtor3, rt, args)) return false;
    int hf = 61; void* hfa[1] = { &hf }; InvokeVoid(g_u.mObjSetHideFlags, rt, hfa);
    bool created = false; InvokeRetValue(g_u.mRtCreate, rt, nullptr, created);
    g_hudRT = rt; g_hudRTGc = g_il2cpp.gchandle_new(rt, false); g_hudRTW = w; g_hudRTH = h;
    if (!MakeRtidFromTexture(rt, g_hudRtidBytes)) return false;
    rlog::Write("HUDSHEET texture %dx%d", w, h);
    return true;
}
static bool EnsureHudView(Il2CppObject* gameView) {
    if (g_hudView && g_eyeViewOwner && GetRefField(gameView, g_u.fViewOwner) == g_eyeViewOwner) return true;
    if (g_hudView) { InvokeVoid(g_u.mViewDispose, g_hudView, nullptr); if (g_hudViewGc) g_il2cpp.gchandle_free(g_hudViewGc); g_hudView = nullptr; g_hudViewGc = 0; }
    Il2CppObject* owner = GetRefField(gameView, g_u.fViewOwner);
    int type = GetValField<int32_t>(gameView, g_u.fViewType);
    Il2CppObject* v = g_il2cpp.object_new(g_u.cView);
    void* args[2] = { &type, owner };
    if (!v || !owner || !InvokeVoid(g_u.mViewCtor, v, args)) return false;
    g_hudView = v; g_hudViewGc = g_il2cpp.gchandle_new(v, false);
    rlog::Write("HUDSHEET HUD view made (type %d)", type);
    return true;
}
// Render the UI camera alone into the HUD sheet (cleared to transparent). Returns false on failure (caller falls back).
// Cloud shadows scroll with an offset each view's MainLight object advances for itself, so two views drift apart (seen 2026-12-23: one
// eye lit, the other in cloud shadow, constant while paused). The right eye takes the left eye's offset, frame stamp included.
std::atomic<bool> g_cloudSync{true};
static void SyncCloudShadows(Il2CppObject* from, Il2CppObject* to) {
    if (!g_cloudSync.load() || !from || !to || from == to) return;
    static FieldInfo *fMl = nullptr, *f[3] = {}; static size_t sz[3] = { 8, 8, 4 }; static bool tried = false;
    if (!fMl && !tried) fMl = g_il2cpp.class_get_field_from_name(from->klass, "m_mainLight");
    if (!fMl) { if (!tried) rlog::Write("CLOUDSYNC m_mainLight missing"); tried = true; return; }
    Il2CppObject *a = GetRefField(from, fMl), *b = GetRefField(to, fMl);
    if (!a || !b) return;
    if (!f[0] && !tried) {
        static const char* n[3] = { "m_CloudShadowsOffset", "m_CloudShadowsDistortOffset", "m_CloudShadowsLastUpdateFrame" };
        for (int i = 0; i < 3; i++) f[i] = g_il2cpp.class_get_field_from_name(a->klass, n[i]);
        tried = true;
        rlog::Write("CLOUDSYNC both eyes share the cloud-shadow position: %s", f[0] && f[1] && f[2] ? "on" : "fields missing");
    }
    for (int i = 0; i < 3; i++) if (f[i]) { const size_t o = g_il2cpp.field_get_offset(f[i]); memcpy((uint8_t*)b + o, (uint8_t*)a + o, sz[i]); }
}

// HUDSIZE: the game's HUD canvases (playerHUD/...) scale by their reference resolution, so asking for a larger reference makes every
// element smaller around its OWN anchor: nothing is cut or moved. Menus and tooltips (playerOverlay) keep their size.
std::atomic<bool> g_hudScaleDirty{true};
using fn_ScalerEnable = void (*)(Il2CppObject*, const MethodInfo*);
fn_ScalerEnable orig_ScalerEnable = nullptr;
static void Hook_ScalerEnable(Il2CppObject* s, const MethodInfo* m) { orig_ScalerEnable(s, m); g_hudScaleDirty.store(true); }
static void ApplyHudSize(float want) {
    ch::Install(); ch::size.store(want);
    static float applied = -1.0f; static uint64_t last = 0;
    if (want != applied) g_hudScaleDirty.store(true);
    if (!g_hudScaleDirty.load() || g_gameViewRenders - last < 20) return;
    static Il2CppClass* c = nullptr; static FieldInfo *fRef = nullptr, *fMode = nullptr; static bool tried = false;
    if (!tried) {
        tried = true; c = g_il2cpp.FindClassAnywhere("UnityEngine.UI", "CanvasScaler");
        if (c) { fRef = g_il2cpp.class_get_field_from_name(c, "m_ReferenceResolution"); fMode = g_il2cpp.class_get_field_from_name(c, "m_UiScaleMode"); }
        const MethodInfo* m = c ? FindMethod(c, "OnEnable", 0) : nullptr;
        MH_STATUS h = m ? MH_CreateHook((void*)m->methodPointer, (void*)&Hook_ScalerEnable, (void**)&orig_ScalerEnable) : MH_ERROR_FUNCTION_NOT_FOUND;
        if (h == MH_OK) h = MH_EnableHook((void*)m->methodPointer);
        rlog::Write("HUDSIZE game HUD scaling: %s (new-canvas hook %d)", fRef && fMode ? "ready" : "CanvasScaler fields missing", (int)h);
    }
    last = g_gameViewRenders; g_hudScaleDirty.store(false); applied = want;
    if (!fRef || !fMode) return;
    struct Rec { float ox, oy, sx, sy; };
    static std::unordered_map<Il2CppObject*, Rec> recs;
    std::unordered_map<Il2CppObject*, Rec> now;
    LARGE_INTEGER q0, q1, qf; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
    Il2CppArray* all = FindAll(c); int n = 0, other = 0;
    for (uintptr_t i = 0; all && i < all->max_length; i++) {
        Il2CppObject* o = ArrData(all)[i];
        if (!IsUnityObjAlive(o)) continue;
        if (PathOf(o).find("playerHUD(Clone)") == std::string::npos) continue;
        if (*reinterpret_cast<int*>((uint8_t*)o + g_il2cpp.field_get_offset(fMode)) != 1) { other++; continue; }   // only "scale with screen size"
        float* r = reinterpret_cast<float*>((uint8_t*)o + g_il2cpp.field_get_offset(fRef));
        Rec k{ r[0], r[1], 0, 0 };
        auto it = recs.find(o);
        if (it != recs.end() && it->second.sx == r[0] && it->second.sy == r[1]) { k.ox = it->second.ox; k.oy = it->second.oy; }   // still ours: keep the game's value
        r[0] = k.sx = k.ox / want; r[1] = k.sy = k.oy / want;
        now[o] = k; n++;
    }
    recs.swap(now);
    QueryPerformanceCounter(&q1);
    static int logs = 0;
    if (logs++ < 12) rlog::Write("HUDSIZE %.0f%%: %d HUD canvases set, %d of another kind left alone (%.1f ms)", want * 100.0f, n, other, 1000.0 * (q1.QuadPart - q0.QuadPart) / (double)qf.QuadPart);
}

static bool RenderHudSheet(fn_ViewRenderFwd render, uint64_t context, Il2CppObject* gameView, Il2CppObject* cameraUI, const MethodInfo* method) {
    int w = 1920, h = 1080, pw = 0, ph = 0;
    InvokeRetValue(g_u.mCamGetPixelW, cameraUI, nullptr, pw);
    InvokeRetValue(g_u.mCamGetPixelH, cameraUI, nullptr, ph);
    if (pw > 64 && ph > 64) { float s = fminf(1.0f, 1920.0f / (float)pw); w = (int)(pw * s); h = (int)(ph * s); }
    if (!EnsureHudRT(w, h) || !EnsureHudView(gameView) || !g_cmd) return false;
    Il2CppObject* oldTarget = InvokeRetObj(g_u.mCamGetTargetTex, cameraUI, nullptr);
    if (!IsUnityObjAlive(oldTarget)) oldTarget = nullptr;
    // clear the sheet to (0,0,0,0) inside the render context, before the UI draws
    if (g_u.mCmdSetRT && g_u.mCmdClearRT) {
        InvokeVoid(g_u.mCmdClear, g_cmd, nullptr);
        void* sa[1] = { g_hudRtidBytes.data() }; InvokeVoid(g_u.mCmdSetRT, g_cmd, sa);
        bool cd = true, cc = true; float col[4] = { 0, 0, 0, 0 };
        void* ca[3] = { &cd, &cc, col }; InvokeVoid(g_u.mCmdClearRT, g_cmd, ca);
        void* ex[1] = { g_cmd }; InvokeVoid(g_u.mCtxExecCmd, &context, ex);
    }
    { void* a[1] = { g_hudRT }; InvokeVoid(g_u.mCamSetTargetTex, cameraUI, a); }
    bool ok = true;
    g_inEyeRender = true;
    g_traceWhere = 2;
    try { hm::Drawing dv(gameView, g_hudView); render(g_hudView, context, cameraUI, cameraUI, method); } catch (...) { ok = false; }
    g_traceWhere = -1;
    g_inEyeRender = false;
    { void* a[1] = { oldTarget }; InvokeVoid(g_u.mCamSetTargetTex, cameraUI, a); }
    if (ok) { g_hudRenders++; if (g_hudRenders == 200 || g_hudRenders == g_hudCheckAt) g_hudSelfCheck.store(true); }
    else { g_hudFailures++; rlog::Write("HUDSHEET the HUD render threw - HUD goes back into the picture"); }
    return ok;
}

// ---- the stereo entry: MoonRenderPipelineView.Render(ScriptableRenderContext context, Camera camera, Camera cameraUI) ----
using fn_ViewRender = void (*)(Il2CppObject* self, uint64_t context, Il2CppObject* camera, Il2CppObject* cameraUI, const MethodInfo* method);
fn_ViewRender orig_ViewRender = nullptr;

static void Hook_ViewRender(Il2CppObject* self, uint64_t context, Il2CppObject* camera, Il2CppObject* cameraUI, const MethodInfo* method) {
    g_viewRenders++;
    if (g_inEyeRender) { orig_ViewRender(self, context, camera, cameraUI, method); return; }

    bool isGame = false;
    if (!g_u.mViewIsGameView || !InvokeRetValue(g_u.mViewIsGameView, self, nullptr, isGame) || !isGame || !IsUnityObjAlive(camera)) {
        orig_ViewRender(self, context, camera, cameraUI, method);
        return;
    }
    g_gameViewRenders++;
    MainThreadFrameTasks();

    // Log the game camera once per change (name, size, fov)
    {
        int pw = 0, ph = 0; float fov = 0.0f; bool ortho = false;
        InvokeRetValue(g_u.mCamGetPixelW, camera, nullptr, pw);
        InvokeRetValue(g_u.mCamGetPixelH, camera, nullptr, ph);
        InvokeRetValue(g_u.mCamGetFov, camera, nullptr, fov);
        InvokeRetValue(g_u.mCamGetOrtho, camera, nullptr, ortho);
        char sig[256];
        snprintf(sig, sizeof(sig), "'%s' %dx%d fov=%.1f ortho=%d ui='%s' type=%d", GetObjName(camera).c_str(), pw, ph, fov, ortho ? 1 : 0,
                 IsUnityObjAlive(cameraUI) ? GetObjName(cameraUI).c_str() : "<none>", GetValField<int32_t>(self, g_u.fViewType));
        if (g_lastCamSig != sig) { g_lastCamSig = sig; rlog::Write("SCENE game view camera %s -> %s", sig, (!ortho && fov >= 30.0f) ? "3D (gameplay camera)" : "flat (menu / logo / loading camera)"); }
        g_loadThisFrame = ldl::Step();
        g_camIsGameplay = !ortho && fov >= 30.0f && g_loadThisFrame != ld::kLoading;   // under a loading screen the world camera already runs: that picture is still a flat page
    }

    // Start the headset once the game view renders (D3D11 only: our headset link opens Unity's D3D11 textures)
    if (!g_vrStarted.load() && g_vrEnabled.load() && g_gameViewRenders >= 120) {
        VrConfig sc;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); sc = g_cfg; }
        if (!g_isD3D11.load()) {
            static bool told = false;
            if (!told) {
                told = true;
                g_statusLine = "Game is on Direct3D 12: start it with the VR launcher (-force-d3d11)";
                rlog::Write("VR NOT STARTED: graphics device type %d is not Direct3D 11 (2). Start the game with -force-d3d11 (VR launcher).", g_deviceType.load());
            }
        } else if (sc.autoStart) {
            g_vrStarted.store(true);
            int pw = 1920, ph = 1080;
            InvokeRetValue(g_u.mCamGetPixelW, camera, nullptr, pw);
            InvokeRetValue(g_u.mCamGetPixelH, camera, nullptr, ph);
            rlog::Write("VR starting OpenXR host (camera %dx%d, stage %.2f m at %.2f m)", pw, ph, sc.stageWidth, sc.stageDistance);
            g_statusLine = "starting headset";
            g_xr.Start(g_modDir, sc, pw, ph, [](ID3D11Device* d, ID3D11DeviceContext* c, int w, int h, bool& vis) { g_menu.DrawD3D11(d, c, w, h, vis); });
        }
    }

    if (g_wantViewReset.exchange(false)) DropEyeViews("asked");

    if (g_isD3D11.load() && g_selfcheckRetry.load() == 1 && g_gameViewRenders % 1800 == 0 && g_selfcheckTries.fetch_add(1) < 4) {
        std::lock_guard<std::mutex> lk(g_diagMtx);
        if (g_diagJob.kind == DiagJobKind::None) {
            g_selfcheckRetry.store(0);
            g_stereoRetryPending.store(true);
            g_diagJob = { DiagJobKind::EyeCheck, 8, 0.0f, "auto_eyecheck" };
            rlog::Write("SELFCHECK retry: queued auto_eyecheck (stereo pair follows)");
        }
    }
    if (g_isD3D11.load() && g_stereoRetryPending.load() && g_selfcheckRetry.load() == 0 && g_gameViewRenders % 1800 == 300) {
        std::lock_guard<std::mutex> lk(g_diagMtx);
        if (g_diagJob.kind == DiagJobKind::None) { g_stereoRetryPending.store(false); g_diagJob = { DiagJobKind::Stereo, 8, 0.064f, "auto_stereoshot" }; }
    }
    // [VR] Tests=1 only: automatic self-checks once per launch (~10 s and ~15 s of game-view rendering): logged as SELFCHECK lines
    if (g_cfg.tests && g_isD3D11.load() && (g_gameViewRenders == 600 || g_gameViewRenders == 900)) {
        std::lock_guard<std::mutex> lk(g_diagMtx);
        if (g_diagJob.kind == DiagJobKind::None) {
            if (g_gameViewRenders == 600) g_diagJob = { DiagJobKind::EyeCheck, 8, 0.0f, "auto_eyecheck" };
            else g_diagJob = { DiagJobKind::Stereo, 8, 0.064f, "auto_stereoshot" };
            rlog::Write("SELFCHECK queued %s", g_diagJob.tag.c_str());
        }
    }

    if (g_wantProbe.exchange(false)) {
        auto xs = g_xr.GetStats();
        int vsync = -1, tfps = -2, sw = 0, sh = 0;
        InvokeRetValue(g_u.mQualGetVSync, nullptr, nullptr, vsync);
        InvokeRetValue(g_u.mAppGetTargetFps, nullptr, nullptr, tfps);
        InvokeRetValue(g_u.mScreenGetW, nullptr, nullptr, sw);
        InvokeRetValue(g_u.mScreenGetH, nullptr, nullptr, sh);
        Il2CppObject* out = GetRefField(self, g_u.fViewOutputRT);
        Il2CppObject* tgt = InvokeRetObj(g_u.mCamGetTargetTex, camera, nullptr);
        rlog::Write("PROBE device=%d screen=%dx%d cam %s target=%s viewOutputRT=%p(%s) pivot=(%.2f %.2f %.2f) focus=%s(%.2f) vsync=%d tfps=%d xr=%d/%d rt='%s' eyes=%dx%d views=%p/%p",
                    g_deviceType.load(), sw, sh, g_lastCamSig.c_str(), IsUnityObjAlive(tgt) ? GetObjName(tgt).c_str() : "<screen>",
                    out, g_u.viewOutputRTType.c_str(), g_lastPivot.x, g_lastPivot.y, g_lastPivot.z, g_lastFocusSrc, g_lastFocus, vsync, tfps,
                    xs.state, xs.sessionState, xs.runtimeName.c_str(), g_eyeRTW, g_eyeRTH, g_eyeView[0], g_eyeView[1]);
    }

    DiagJob diag{};
    bool hasDiag = false;
    {
        std::lock_guard<std::mutex> lk(g_diagMtx);
        if (g_diagJob.kind != DiagJobKind::None) {
            diag = g_diagJob; hasDiag = true;
            if (g_diagJob.warmupLeft > 0) g_diagJob.warmupLeft--; else g_diagJob.kind = DiagJobKind::None;
        }
    }

    bool doVr = g_vrEnabled.load() && g_xr.IsReady() && g_isD3D11.load();
    XrFramePose pose{};
    if (doVr) {
        ApplyPacingSettings();
        sm::Install();
        { static bool once = false; if (!once) { once = true; fx::Install(); } }
        if (!g_xr.BeginGameFrame(pose, sm::latched ? 0 : 20) || !pose.shouldRender) doVr = false;   // newest head pose; this frame's tick was taken at its start
        if (sm::latched) pose.tick = sm::due; else sm::tick = pose.tick;
    }
    if (!doVr && !(hasDiag && g_isD3D11.load())) {
        if (fx::asset) fx::Apply(self, VrConfig{}, false);
        orig_ViewRender(self, context, camera, cameraUI, method);
        return;
    }

    VrConfig cfg;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); cfg = g_cfg; }

    // Eye image size: headset pixel density across the stage, at the camera's aspect
    int camW = 1920, camH = 1080;
    InvokeRetValue(g_u.mCamGetPixelW, camera, nullptr, camW);
    InvokeRetValue(g_u.mCamGetPixelH, camera, nullptr, camH);
    float aspect = (camH > 0) ? (float)camW / (float)camH : 16.0f / 9.0f;
    int eyeW = g_xr.IsReady() ? g_xr.RecommendedStageWidth(cfg.stageWidth, cfg.stageDistance, cfg.resScale) : camW;
    const float overscan = g_u.mCamSetFov ? g_overscan.load() : 1.0f;
    if (g_camIsGameplay || ldl::on.load()) eyeW = ((int)roundf(eyeW * overscan) / 2) * 2;   // same sharpness across the window; one size for menus, loading and play: a new size empties the headset for a moment
    int eyeH = ((int)roundf(eyeW / aspect) / 2) * 2;
    // While the Resolution slider moves: at most one new picture size every 150 ms (each one rebuilds the eye pictures and DLSS)
    static DWORD lastSize = 0;
    if (g_eyeRTW && (eyeW != g_eyeRTW || eyeH != g_eyeRTH)) { if (GetTickCount() - lastSize < 150 && g_menu.IsOpen()) { eyeW = g_eyeRTW; eyeH = g_eyeRTH; } else lastSize = GetTickCount(); }
    fx::Apply(self, cfg, doVr);
    if (!EnsureEyeRTs(eyeW, eyeH)) { orig_ViewRender(self, context, camera, cameraUI, method); return; }

    bool useEyeViews = cfg.eyeViews && EnsureEyeViews(self);

    // Camera state we change per eye, restored afterwards
    Il2CppObject* camTr = InvokeRetObj(g_u.mCompGetTransform, camera, nullptr);
    Vec3 origPos{}, camRight{1, 0, 0}, camUp{0, 1, 0}, camFwd{0, 0, 1};
    Mat4 origView{}, origProj{};
    float nearP = 0.3f;
    InvokeRetValue(g_u.mCamGetWorldToCam, camera, nullptr, origView);
    InvokeRetValue(g_u.mCamGetProj, camera, nullptr, origProj);
    InvokeRetValue(g_u.mCamGetNear, camera, nullptr, nearP);
    if (IsUnityObjAlive(camTr)) {
        InvokeRetValue(g_u.mTransGetPosition, camTr, nullptr, origPos);
        InvokeRetValue(g_u.mTransGetRight, camTr, nullptr, camRight);
        InvokeRetValue(g_u.mTransGetUp, camTr, nullptr, camUp);
        InvokeRetValue(g_u.mTransGetForward, camTr, nullptr, camFwd);
    }
    Il2CppObject* origTarget = InvokeRetObj(g_u.mCamGetTargetTex, camera, nullptr);
    if (!IsUnityObjAlive(origTarget)) origTarget = nullptr;

    // WORLD SCALE: the only free number of a window view is how deep in the scene the glass sits (dGlass, game metres). Eye
    // separation follows it (unitsPerMetre), so the sky always lands at exactly one eye-width of shift. Never scale the
    // separation alone: below 100 % the eyes would have to diverge, above it everything is squeezed onto the glass.
    float p00 = fabsf(origProj.at(0, 0));
    const float dGlass = fmaxf(cfg.focusDist > 0.5f ? cfg.focusDist : kGlassDepth / fminf(fmaxf(cfg.worldScale, 0.5f), 4.0f), nearP * 2.0f);
    g_lastFocus = dGlass; g_lastFocusSrc = cfg.focusDist > 0.5f ? "manual" : "scale";
    float stageWorldW = (p00 > 1e-4f) ? (2.0f * dGlass / p00) : dGlass;
    float unitsPerMetre = stageWorldW / fmaxf(cfg.stageWidth, 0.3f);
    g_prCam = origPos; g_prF = camFwd; g_prR = camRight; g_prU = camUp;
    g_currentRenderPose = pose;   // set before the eye loop: the loop writes the per-eye window mapping into it
    // HUD as its own panel (mode 1) only in gameplay: in menus the game camera IS the UI camera, keep that picture whole
    const int hudNow = cfg.hudMode == 2 && !ch::Recent(ch::hudTick) ? 1 : cfg.hudMode;   // "Hidden" hides the gameplay HUD, never a tutorial or message page
    const bool menuOpen = g_camIsGameplay && (ch::Recent(ch::menuTick) || ch::OtherPageOpen());
    const bool hudSeparate = (hudNow == 1 || hudNow == 2) && IsUnityObjAlive(cameraUI) && cameraUI != camera && g_camIsGameplay && g_hudFailures < 3 && !menuOpen;
    // map, inventory...: the page goes on its own layer at the window and the world stays in 3D (menupage.hpp). Flat = the page inside both pictures, as before.
    const bool page3D = menuOpen && doVr && !hasDiag && cfg.menuWorld3D && cfg.captureMode == 0 && IsUnityObjAlive(cameraUI) && cameraUI != camera && pgl::Can();
    if (!cfg.menuWorld3D) pgl::Reset();   // choosing Flat and then 3D again gives it a new chance
    const bool flatPage = menuOpen && !page3D; g_pageThisFrame = page3D;
    { static int was = -1; static int logs = 0; const int now = (hudSeparate ? 1 : 0) | (menuOpen ? 2 : 0) | (page3D ? 4 : 0); if (now != was && logs++ < 60) rlog::Write("HUDROUTE %s%s", page3D ? "page on its own layer, world in 3D" : hudSeparate ? "gameplay HUD on its own layer" : "game UI inside the picture", menuOpen ? ", menu page open" : ""); was = now; }
    g_hudThisFrame = false;
    bool usePosShift = cfg.camPosShift && IsUnityObjAlive(camTr) && g_u.mTransSetPosition;
    bool centreOnly = g_stereoOff.load() || !g_camIsGameplay || flatPage || (hasDiag && diag.kind == DiagJobKind::EyeCheck);
    {
        static int camLog = 0;
        if (g_wantCamLog.exchange(false) || camLog++ == 600)
            rlog::Write("CAMPOS cam=(%.2f %.2f %.2f) fwd=(%.3f %.3f %.3f) pivot=(%.2f %.2f %.2f) pivot-along-fwd=%.2f near=%.3f p00=%.4f p11=%.4f",
                        origPos.x, origPos.y, origPos.z, camFwd.x, camFwd.y, camFwd.z, g_lastPivot.x, g_lastPivot.y, g_lastPivot.z,
                        (g_lastPivot.x - origPos.x) * camFwd.x + (g_lastPivot.y - origPos.y) * camFwd.y + (g_lastPivot.z - origPos.z) * camFwd.z,
                        nearP, origProj.at(0, 0), origProj.at(1, 1));
    }
    LARGE_INTEGER qf{}, q0{}, q1{};
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q0);

    // a page inside the picture fills the window exactly: no margin there
    const float wide = g_camIsGameplay && !flatPage && !g_offAxisProj.load() && overscan > 1.0f ? overscan : 1.0f;
    float origFov = 0.0f;
    if (wide > 1.0f) {
        InvokeRetValue(g_u.mCamGetFov, camera, nullptr, origFov);
        float f = 2.0f * atanf(tanf(origFov * 0.00872664626f) * wide) * 57.2957795f;
        void* a[1] = { &f }; InvokeVoid(g_u.mCamSetFov, camera, a);
    }
    bool ok = true;
    rbl::Begin(cfg.stereoWay == 1, doVr && !hasDiag && !centreOnly && !g_stereoOff.load() && useEyeViews && g_ownLeft.load() && cfg.captureMode == 0 && usePosShift && !g_offAxisProj.load() && g_copyRoute.load() == 0);
    if (rbl::plan.on) for (int e = 0; e < 2; e++) {
        Vec3 local{ e == 0 ? -0.032f : 0.032f, 0, 0 };
        if (pose.viewsValid) local = RotateInvYaw(pose.viewQy, pose.viewQw, Vec3{ pose.eye[e].px - pose.viewPx, pose.eye[e].py - pose.viewPy, pose.eye[e].pz - pose.viewPz });
        rbl::off[e] = Vec3{ local.x * unitsPerMetre, local.y * unitsPerMetre, local.z * unitsPerMetre };
    }
    for (int eye = 0; eye < 2 && ok; eye++) {
        float ex = 0, ey = 0, ez = 0;
        if (!centreOnly) {
            if (hasDiag && diag.kind == DiagJobKind::Stereo) {
                ex = (eye == 0 ? -0.5f : 0.5f) * diag.stereoSep * unitsPerMetre;
            } else if (doVr) {
                Vec3 local{ eye == 0 ? -0.032f : 0.032f, 0, 0 };
                if (pose.viewsValid) {
                    Vec3 rel{ pose.eye[eye].px - pose.viewPx, pose.eye[eye].py - pose.viewPy, pose.eye[eye].pz - pose.viewPz };
                    local = RotateInvYaw(pose.viewQy, pose.viewQw, rel);
                }
                ex = local.x * unitsPerMetre;
                ey = local.y * unitsPerMetre;
                ez = local.z * unitsPerMetre;
            }
        }
        if (usePosShift) {
            Vec3 np{ origPos.x + camRight.x * ex + camUp.x * ey - camFwd.x * ez,
                     origPos.y + camRight.y * ex + camUp.y * ey - camFwd.y * ez,
                     origPos.z + camRight.z * ex + camUp.z * ey - camFwd.z * ez };
            void* a[1] = { &np };
            InvokeVoid(g_u.mTransSetPosition, camTr, a);
        } else {
            Mat4 v = MatMul(MatTranslate(-ex, -ey, -ez), origView);
            void* a[1] = { &v };
            InvokeVoid(g_u.mCamSetWorldToCam, camera, a);
        }
        g_currentRenderPose.eyeOff[eye][0] = ex * p00; g_currentRenderPose.eyeOff[eye][1] = ey * fabsf(origProj.at(1, 1)); g_currentRenderPose.eyeOff[eye][2] = ez;
        g_currentRenderPose.glass = dGlass;
        Mat4 pr = BuildOffAxisProjection(origProj, nearP, dGlass, ex, ey, ez, 0.0f);
        g_curEyeProj = pr; g_curEye = eye;
        if (!g_camIsGameplay) {
            g_currentRenderPose.uvx[eye][0] = 1.0f; g_currentRenderPose.uvx[eye][1] = 0.0f;
            g_currentRenderPose.uvx[eye][2] = 1.0f; g_currentRenderPose.uvx[eye][3] = 0.0f;
        } else if (g_offAxisProj.load()) {
            void* a[1] = { &pr }; InvokeVoid(g_u.mCamSetProj, camera, a);
            g_currentRenderPose.uvx[eye][0] = 1.0f; g_currentRenderPose.uvx[eye][1] = 0.0f;
            g_currentRenderPose.uvx[eye][2] = 1.0f; g_currentRenderPose.uvx[eye][3] = 0.0f;
        } else {
            // 2D window mapping: the eye at (ex,ey) and distance D' = dGlass + ez from the glass sees the window
            // [-halfW, halfW] at image ndc (X - ex) / (D' * tan) -> ndc_img = ndc_stage * dGlass/D' - ex*p00/D'
            const float p00a = fabsf(origProj.at(0, 0)), p11a = fabsf(origProj.at(1, 1));
            const float dG = dGlass;
            const float dEye = fmaxf(dG + ez, dG * 0.25f);
            g_currentRenderPose.uvx[eye][0] = dG / dEye / wide;
            g_currentRenderPose.uvx[eye][1] = -ex * p00a / dEye / wide;
            g_currentRenderPose.uvx[eye][2] = dG / dEye / wide;
            g_currentRenderPose.uvx[eye][3] = -ey * p11a / dEye / wide;
        }
        if (!rbl::Draw(eye)) continue;   // Stereo Rebuild makes this eye out of the other one (the window mapping above is still its own)
        if (cfg.captureMode == 0) { void* a[1] = { g_eyeRT[eye] }; InvokeVoid(g_u.mCamSetTargetTex, camera, a); }

        // The game switches parts of its world on (the real ground, rocks) only when its OWN view is drawn: the left eye uses it.
        Il2CppObject* v = useEyeViews && !(eye == 0 && g_ownLeft.load()) ? g_eyeView[eye] : self;
        if (rbl::plan.on) rbl::Before(eye, v, self, g_eyeView[1]);
        else if (eye == 1 && useEyeViews) SyncCloudShadows(g_ownLeft.load() ? self : g_eyeView[0], g_eyeView[1]);
        g_traceWhere = eye;
        if (g_cbScan.load() > 0) {
            std::lock_guard<std::mutex> lk(g_cbMtx);
            if (eye == 0) { if (g_camHistN < 4) g_camHistN++; for (int h = g_camHistN - 1; h > 0; h--) g_camHist[h] = g_camHist[h - 1]; memcpy(g_camHist[0].c, &origPos, 12); }
            float ep[3] = { origPos.x + camRight.x * ex + camUp.x * ey - camFwd.x * ez, origPos.y + camRight.y * ex + camUp.y * ey - camFwd.y * ez,
                            origPos.z + camRight.z * ex + camUp.z * ey - camFwd.z * ez };
            memcpy(eye == 0 ? g_camHist[0].e0 : g_camHist[0].e1, ep, 12);
        }
        g_inEyeRender = true;
        try {
            const bool pageHere = page3D && eye == (rbl::plan.skip ? rbl::plan.draw : 0);   // the page is painted once, along with one eye
            const bool uiOut = page3D ? !pageHere : hudSeparate && (hudNow == 2 || g_hudPanelOk.load());
            pgl::For pageFor(pageHere ? v : nullptr);
            ch::SlotFit slots(uiOut ? 0 : g_eyeRTW, g_eyeRTH);
            hm::Drawing dv(self, v);
            orig_ViewRender(v, context, camera, uiOut ? nullptr : cameraUI, method);
        } catch (...) {
            ok = false;
            g_eyeFailures++;
            rlog::Write("EYES eye %d render threw a game exception: eye views dropped, this frame drawn flat", eye);
        }
        g_inEyeRender = false;
        rbl::After(eye);
        if (ok && (eye == 0 || rbl::plan.skip)) fx::AfterEye(v);

        if (ok && cfg.captureMode == 1) {
            Il2CppObject* out = GetRefField(v, g_u.fViewOutputRT);
            if (g_u.viewOutputRTType != "UnityEngine.RenderTexture" || !BlitIntoEye(&context, out, eye)) {
                static int miss = 0;
                if (miss++ < 5) rlog::Write("EYES capture mode 1: view output %p (%s) could not be copied", out, g_u.viewOutputRTType.c_str());
            }
        }
    }

    g_traceWhere = -1;
    // Restore the camera exactly
    if (wide > 1.0f) { void* a[1] = { &origFov }; InvokeVoid(g_u.mCamSetFov, camera, a); }
    if (usePosShift) { void* a[1] = { &origPos }; InvokeVoid(g_u.mTransSetPosition, camTr, a); }
    else InvokeVoid(g_u.mCamResetWorldToCam, camera, nullptr);
    if (g_offAxisProj.load()) InvokeVoid(g_u.mCamResetProj, camera, nullptr);
    if (cfg.captureMode == 0) { void* a[1] = { origTarget }; InvokeVoid(g_u.mCamSetTargetTex, camera, a); }

    if (g_camIsGameplay) ApplyHudSize(cfg.hudMode != 2 && doVr ? fminf(fmaxf(cfg.hudScale, 0.3f), 1.0f) : 1.0f);
    if (ok && hudSeparate && hudNow == 1 && doVr) g_hudThisFrame = RenderHudSheet(orig_ViewRender, context, self, cameraUI, method);
    if (!ok) {
        DropEyeViews("an eye render failed");
        orig_ViewRender(self, context, camera, cameraUI, method);
        return;
    }

    wh::Fill(g_currentRenderPose, origPos, camFwd);
    sm::EndRender(origPos, g_camIsGameplay);
    if (doVr) { QueueEyeEvent(&context, kEventSubmitXr, "", false); g_vrPairs++; }
    if (hasDiag && diag.warmupLeft == 0) QueueEyeEvent(&context, kEventDumpEyes, diag.tag, diag.kind == DiagJobKind::Stereo);

    // Desktop window: 1 = left eye copied to the screen, 2 = the game's own flat render as well (costs a third render)
    if (cfg.mirror == 2 || (cfg.mirror == 1 && cfg.captureMode == 1 && !useEyeViews)) {
        orig_ViewRender(self, context, camera, cameraUI, method);
    } else if (cfg.mirror == 1 && g_u.mGfxBlitToRt) {
        void* a[2] = { g_eyeRT[0], nullptr };
        InvokeVoid(g_u.mGfxBlitToRt, nullptr, a);
    }

    // trace: armed -> record from the end of this frame through the whole next one -> dump
    {
        static uint64_t gameplayFrames = 0;
        static bool autoDone = false;
        if (g_camIsGameplay) gameplayFrames++;
        if (false && !autoDone && gameplayFrames == 900) { autoDone = true; if (g_traceState.load() == 0) { g_traceState.store(1); rlog::Write("TRACE armed automatically (10 s of gameplay)"); } }
        int ts = g_traceState.load();
        if (ts == 2) { g_traceState.store(0); TraceDump(origPos); g_cbLogLeft = 4; g_cbUploads = 0; g_cbHitCentre = 0; g_cbHitEye = 0; { std::lock_guard<std::mutex> lk(g_cbMtx); g_cbStatN = 0; } g_cbScanEnd.store(GetTickCount() + 400); g_cbScan.store(1000); g_cbDumpAt = GetTickCount() + 1500; rlog::Write("CBSCAN scanning uploads for 0.4 s"); }
        if (g_cbDumpAt && GetTickCount() > g_cbDumpAt) {
            g_cbDumpAt = 0; g_cbScan.store(0);
            std::lock_guard<std::mutex> lk(g_cbMtx);
            std::string s; char t[64];
            for (int i = 0; i < g_cbStatN; i++) { snprintf(t, sizeof(t), " [%u bytes: centre %d, eye %d]", g_cbStats[i].bytes, g_cbStats[i].centre, g_cbStats[i].eye); s += t; }
            rlog::Write("CBSCAN summary: %llu uploads, %llu with an eye position, %llu with the CENTRE position; by buffer size:%s",
                        (unsigned long long)g_cbUploads.load(), (unsigned long long)g_cbHitEye.load(), (unsigned long long)g_cbHitCentre.load(), s.c_str());
        }

        else if (ts == 1 && g_camIsGameplay) { std::lock_guard<std::mutex> lk(g_traceMtx); g_trace.clear(); g_traceState.store(2); }
    }
    QueryPerformanceCounter(&q1);
    g_accumEyeCpuMs += (q1.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
    g_accumEyeSamples++;
}

// ---- curved world hooks ----
using fn_ViewCurvedEnabled = bool (*)(Il2CppObject* self, const MethodInfo* m);
fn_ViewCurvedEnabled orig_ViewCurvedEnabled = nullptr;
static bool Hook_ViewCurvedEnabled(Il2CppObject* self, const MethodInfo* m) {
    if (g_inEyeRender && g_curvedOff.load()) return false;
    return orig_ViewCurvedEnabled(self, m);
}
using fn_ViewSetupCurved = void (*)(Il2CppObject* self, void* state, uint64_t reflection, const MethodInfo* m);
fn_ViewSetupCurved orig_ViewSetupCurved = nullptr;
static void Hook_ViewSetupCurved(Il2CppObject* self, void* state, uint64_t reflection, const MethodInfo* m) {
    orig_ViewSetupCurved(self, state, reflection, m);
    if (!g_inEyeRender || !g_u.fViewCurvedProj || (reflection & 0xff)) return;
    Mat4* cp = reinterpret_cast<Mat4*>(reinterpret_cast<uint8_t*>(self) + g_il2cpp.field_get_offset(g_u.fViewCurvedProj));
    const Mat4& ep = g_curEyeProj;
    if (g_curvedLogLeft > 0) {
        g_curvedLogLeft--;
        rlog::Write("CURVED eye %d: our proj m00=%.4f m02=%.4f m11=%.4f m12=%.4f | game curved proj m00=%.4f m02=%.4f m11=%.4f m12=%.4f m32=%.2f (fix %s)",
                    g_curEye, ep.at(0, 0), ep.at(0, 2), ep.at(1, 1), ep.at(1, 2), cp->at(0, 0), cp->at(0, 2), cp->at(1, 1), cp->at(1, 2), cp->at(3, 2),
                    g_curvedFix.load() ? "on" : "off");
    }
    if (!g_curvedFix.load() || !g_offAxisProj.load()) return;   // the 2D window mapping already carries the eye shift
    // The off-axis shift is a pure NDC offset (third column): copy it; keep the game's own focal scale (its fov compensation).
    float sx = (cp->at(0, 0) * ep.at(0, 0) < 0.0f) ? -1.0f : 1.0f;
    float sy = (cp->at(1, 1) * ep.at(1, 1) < 0.0f) ? -1.0f : 1.0f;
    float sz = (cp->at(3, 2) * ep.at(3, 2) < 0.0f) ? -1.0f : 1.0f;   // same view-axis convention?
    cp->at(0, 2) = ep.at(0, 2) * sx * sz;
    cp->at(1, 2) = ep.at(1, 2) * sy * sz;
}

// Swallow game XInput reads while the VR panel is open (the panel reads the unhooked original)
using fn_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
fn_XInputGetState orig_XInput14 = nullptr;
static DWORD WINAPI Hook_XInput14(DWORD idx, XINPUT_STATE* st) {
    DWORD r = orig_XInput14(idx, st);
    if (r == ERROR_SUCCESS && st && g_menuBlocksGame.load()) memset(&st->Gamepad, 0, sizeof(st->Gamepad));
    return r;
}


// Test runs only (NRTWVR_SIM=1): the virtual pad must work while the player's own window stays in front, and nothing typed there may
// reach the game. The game reads everything through Windows GameInput: switch its background input on, answer "nothing" for all but pads.
using fn_GiReading = HRESULT(STDMETHODCALLTYPE*)(void*, int, void*, void**);
using fn_GiNext = HRESULT(STDMETHODCALLTYPE*)(void*, void*, int, void*, void**);
using fn_PgiUpdate = void* (*)(uint8_t*, void*, const MethodInfo*);
fn_GiReading orig_GiCurrent = nullptr; fn_GiNext orig_GiNext = nullptr; fn_PgiUpdate orig_PgiUpdate = nullptr;
constexpr int kGiPad = 0x40000; constexpr HRESULT kGiNone = (HRESULT)0x838A0003;
static HRESULT STDMETHODCALLTYPE Hook_GiCurrent(void* t, int kind, void* dev, void** out) { if (!(kind & kGiPad)) { if (out) *out = nullptr; return kGiNone; } return orig_GiCurrent(t, kGiPad, dev, out); }
static HRESULT STDMETHODCALLTYPE Hook_GiNext(void* t, void* ref, int kind, void* dev, void** out) { if (!(kind & kGiPad)) { if (out) *out = nullptr; return kGiNone; } return orig_GiNext(t, ref, kGiPad, dev, out); }
static void* Hook_PgiUpdate(uint8_t* self, void* output, const MethodInfo* m) {
    static void* done = nullptr;
    void* gi = self ? *reinterpret_cast<void**>(self + 0x50) : nullptr;
    if (gi && gi != done) {
        done = gi;
        void** vt = *reinterpret_cast<void***>(gi);
        MH_STATUS a = MH_CreateHook(vt[4], (void*)&Hook_GiCurrent, (void**)&orig_GiCurrent), b = MH_CreateHook(vt[5], (void*)&Hook_GiNext, (void**)&orig_GiNext);
        const bool safe = a == MH_OK && b == MH_OK && MH_EnableHook(vt[4]) == MH_OK && MH_EnableHook(vt[5]) == MH_OK;
        const MethodInfo* en = FindMethod(g_il2cpp.FindClassAnywhere("Moon.MInput.GameInputNative", "IGameInput"), "EnableBackgroundInput", 1);
        if (safe && en) reinterpret_cast<void (*)(void*, uint8_t, const MethodInfo*)>(en->methodPointer)(gi, 1, en);
        rlog::Write("[testrun] pad works in the background: %s (keyboard/mouse blocked=%d)", safe && en ? "yes" : "NO", safe);
    }
    return orig_PgiUpdate(self, output, m);
}
static void HookBackgroundPad() {
    if (!nrtw::testrun::on()) return;
    Il2CppClass* c = g_il2cpp.FindClassAnywhere("Moon.MInput", "PlatformGameInput");
    const MethodInfo* m = c ? FindMethod(c, "Update", 1) : nullptr;
    MH_STATUS s = m ? MH_CreateHook((void*)m->methodPointer, (void*)&Hook_PgiUpdate, (void**)&orig_PgiUpdate) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (s == MH_OK) s = MH_EnableHook((void*)m->methodPointer);
    rlog::Write("[testrun] PlatformGameInput.Update hook=%d", (int)s);
}

static void ResolveAndHookAll() {
    g_u.cObject = Core("UnityEngine", "Object");
    g_u.cComponent = Core("UnityEngine", "Component");
    g_u.cCamera = Core("UnityEngine", "Camera");
    g_u.cTransform = Core("UnityEngine", "Transform");
    g_u.cRenderTexture = Core("UnityEngine", "RenderTexture");
    g_u.cTime = Core("UnityEngine", "Time");
    g_u.cQualitySettings = Core("UnityEngine", "QualitySettings");
    g_u.cApplication = Core("UnityEngine", "Application");
    g_u.cScreen = Core("UnityEngine", "Screen");
    g_u.cSystemInfo = Core("UnityEngine", "SystemInfo");
    g_u.cGraphics = Core("UnityEngine", "Graphics");
    g_u.cCommandBuffer = Core("UnityEngine.Rendering", "CommandBuffer");
    g_u.cRenderTargetIdentifier = Core("UnityEngine.Rendering", "RenderTargetIdentifier");
    const char *imgPipe = nullptr, *imgView = nullptr;
    g_u.cPipeline = g_il2cpp.FindClassAnywhere(nullptr, "MoonRenderPipeline", &imgPipe);
    g_u.cView = g_il2cpp.FindClassAnywhere(nullptr, "MoonRenderPipelineView", &imgView);
    rlog::Write("CLASSES MoonRenderPipeline=%p (%s) MoonRenderPipelineView=%p (%s)", g_u.cPipeline, imgPipe ? imgPipe : "-", g_u.cView, imgView ? imgView : "-");

    if (g_u.cObject) {
        g_u.mObjGetName = g_il2cpp.class_get_method_from_name(g_u.cObject, "get_name", 0);
        g_u.mObjSetHideFlags = g_il2cpp.class_get_method_from_name(g_u.cObject, "set_hideFlags", 1);
        g_u.mObjDestroy = g_il2cpp.class_get_method_from_name(g_u.cObject, "Destroy", 1);
        g_u.fObjCachedPtr = g_il2cpp.class_get_field_from_name(g_u.cObject, "m_CachedPtr");
    }
    if (g_u.cComponent) g_u.mCompGetTransform = g_il2cpp.class_get_method_from_name(g_u.cComponent, "get_transform", 0);
    if (g_u.cTransform) {
        g_u.mTransGetPosition = g_il2cpp.class_get_method_from_name(g_u.cTransform, "get_position", 0);
        g_u.mTransSetPosition = g_il2cpp.class_get_method_from_name(g_u.cTransform, "set_position", 1);
        g_u.mTransGetForward = g_il2cpp.class_get_method_from_name(g_u.cTransform, "get_forward", 0);
        g_u.mTransGetRight = g_il2cpp.class_get_method_from_name(g_u.cTransform, "get_right", 0);
        g_u.mTransGetUp = g_il2cpp.class_get_method_from_name(g_u.cTransform, "get_up", 0);
    }
    if (Il2CppClass* c = g_u.cCamera) {
        g_u.mCamGetWorldToCam = g_il2cpp.class_get_method_from_name(c, "get_worldToCameraMatrix", 0);
        g_u.mCamSetWorldToCam = g_il2cpp.class_get_method_from_name(c, "set_worldToCameraMatrix", 1);
        g_u.mCamResetWorldToCam = g_il2cpp.class_get_method_from_name(c, "ResetWorldToCameraMatrix", 0);
        g_u.mCamGetProj = g_il2cpp.class_get_method_from_name(c, "get_projectionMatrix", 0);
        g_u.mCamSetProj = g_il2cpp.class_get_method_from_name(c, "set_projectionMatrix", 1);
        g_u.mCamResetProj = g_il2cpp.class_get_method_from_name(c, "ResetProjectionMatrix", 0);
        g_u.mCamGetPixelW = g_il2cpp.class_get_method_from_name(c, "get_pixelWidth", 0);
        g_u.mCamGetPixelH = g_il2cpp.class_get_method_from_name(c, "get_pixelHeight", 0);
        g_u.mCamGetFov = g_il2cpp.class_get_method_from_name(c, "get_fieldOfView", 0);
        g_u.mCamSetFov = g_il2cpp.class_get_method_from_name(c, "set_fieldOfView", 1);
        g_u.mCamGetNear = g_il2cpp.class_get_method_from_name(c, "get_nearClipPlane", 0);
        g_u.mCamGetFar = g_il2cpp.class_get_method_from_name(c, "get_farClipPlane", 0);
        g_u.mCamGetOrtho = g_il2cpp.class_get_method_from_name(c, "get_orthographic", 0);
        g_u.mCamGetTargetTex = g_il2cpp.class_get_method_from_name(c, "get_targetTexture", 0);
        g_u.mCamSetTargetTex = g_il2cpp.class_get_method_from_name(c, "set_targetTexture", 1);
    }
    if (Il2CppClass* c = g_u.cRenderTexture) {
        void* iter = nullptr;
        while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &iter)) {
            const char* mn = g_il2cpp.method_get_name(m);
            if (mn && strcmp(mn, ".ctor") == 0 && g_il2cpp.method_get_param_count(m) == 3 &&
                g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)) == "System.Int32" &&
                g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 1)) == "System.Int32" &&
                g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 2)) == "System.Int32") { g_u.mRtCtor3 = m; break; }
        }
        g_u.mRtCreate = g_il2cpp.class_get_method_from_name(c, "Create", 0);
        g_u.mRtRelease = g_il2cpp.class_get_method_from_name(c, "Release", 0);
        g_u.mRtIsCreated = g_il2cpp.class_get_method_from_name(c, "IsCreated", 0);
        g_u.mRtGetWidth = g_il2cpp.class_get_method_from_name(c, "get_width", 0);
        g_u.mRtGetHeight = g_il2cpp.class_get_method_from_name(c, "get_height", 0);
    }
    if (Il2CppClass* c = g_u.cRenderTargetIdentifier) {
        uint32_t al = 0;
        g_u.rtidValSize = g_il2cpp.class_value_size(c, &al);
        void* iter = nullptr;
        while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &iter)) {
            const char* mn = g_il2cpp.method_get_name(m);
            if (!mn || g_il2cpp.method_get_param_count(m) != 1) continue;
            if (g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)) == "UnityEngine.Texture") {
                if (strcmp(mn, "op_Implicit") == 0) { g_u.mRtidFromTex = m; g_u.rtidFromTexIsCtor = false; break; }
                if (strcmp(mn, ".ctor") == 0 && !g_u.mRtidFromTex) { g_u.mRtidFromTex = m; g_u.rtidFromTexIsCtor = true; }
            }
        }
    }
    if (Il2CppClass* c = g_u.cCommandBuffer) {
        g_u.mCmdCtor = g_il2cpp.class_get_method_from_name(c, ".ctor", 0);
        g_u.mCmdClear = g_il2cpp.class_get_method_from_name(c, "Clear", 0);
        // This game's build strips CommandBuffer.IssuePluginEvent (run 1: sub=0, black headset); IssuePluginEventAndData survives.
        g_u.mCmdIssuePlugin = g_il2cpp.class_get_method_from_name(c, "IssuePluginEventAndData", 3);
        rlog::Write("PLUGINEVENT CommandBuffer.IssuePluginEventAndData %s", g_u.mCmdIssuePlugin ? "found" : "MISSING - the headset will get no pictures");
        g_u.mCmdBlitTex = FindMethod(c, "Blit", 2, "UnityEngine.Texture");
        g_u.mCmdSetRT = FindMethod(c, "SetRenderTarget", 1, "RenderTargetIdentifier");
        {   // ClearRenderTarget(bool clearDepth, bool clearColor, Color backgroundColor)
            void* it = nullptr;
            while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &it)) {
                const char* mn = g_il2cpp.method_get_name(m);
                if (mn && strcmp(mn, "ClearRenderTarget") == 0 && g_il2cpp.method_get_param_count(m) == 3 &&
                    g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)) == "System.Boolean" &&
                    g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 2)) == "UnityEngine.Color") { g_u.mCmdClearRT = m; break; }
            }
        }
        rlog::Write("HUDSHEET SetRenderTarget %s, ClearRenderTarget %s", g_u.mCmdSetRT ? "found" : "MISSING", g_u.mCmdClearRT ? "found" : "MISSING");
    }
    if (Il2CppClass* c = Core("UnityEngine.Rendering", "ScriptableRenderContext")) g_u.mCtxExecCmd = FindMethod(c, "ExecuteCommandBuffer", 1);
    if (Il2CppClass* c = g_u.cGraphics) {
        g_u.mGfxExecCmd = FindMethod(c, "ExecuteCommandBuffer", 1);
        void* iter = nullptr;
        while (const MethodInfo* m = g_il2cpp.class_get_methods(c, &iter)) {
            const char* mn = g_il2cpp.method_get_name(m);
            if (mn && strcmp(mn, "Blit") == 0 && g_il2cpp.method_get_param_count(m) == 2 &&
                g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)) == "UnityEngine.Texture" &&
                g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 1)) == "UnityEngine.RenderTexture") { g_u.mGfxBlitToRt = m; break; }
        }
    }
    if (g_u.cTime) {
        g_u.mTimeGetTime = g_il2cpp.class_get_method_from_name(g_u.cTime, "get_time", 0);
        g_u.mTimeGetTimeScale = g_il2cpp.class_get_method_from_name(g_u.cTime, "get_timeScale", 0);
        g_u.mTimeSetTimeScale = g_il2cpp.class_get_method_from_name(g_u.cTime, "set_timeScale", 1);
    }
    if (g_u.cQualitySettings) {
        g_u.mQualGetVSync = g_il2cpp.class_get_method_from_name(g_u.cQualitySettings, "get_vSyncCount", 0);
        g_u.mQualSetVSync = g_il2cpp.class_get_method_from_name(g_u.cQualitySettings, "set_vSyncCount", 1);
    }
    if (g_u.cApplication) {
        g_u.mAppGetTargetFps = g_il2cpp.class_get_method_from_name(g_u.cApplication, "get_targetFrameRate", 0);
        g_u.mAppSetTargetFps = g_il2cpp.class_get_method_from_name(g_u.cApplication, "set_targetFrameRate", 1);
    }
    if (g_u.cScreen) {
        g_u.mScreenGetW = g_il2cpp.class_get_method_from_name(g_u.cScreen, "get_width", 0);
        g_u.mScreenGetH = g_il2cpp.class_get_method_from_name(g_u.cScreen, "get_height", 0);
    }
    if (g_u.cSystemInfo) g_u.mSysGetDeviceType = g_il2cpp.class_get_method_from_name(g_u.cSystemInfo, "get_graphicsDeviceType", 0);
    g_u.icallGetNativeTexPtr = (UnityRefs::fn_GetNativeTexPtrInjected)g_il2cpp.resolve_icall("UnityEngine.Texture::GetNativeTexturePtr_Injected");

    if (Il2CppClass* c = g_u.cView) {
        g_u.mViewRender = FindMethod(c, "Render", 3);
        g_u.mViewCtor = FindMethod(c, ".ctor", 2);
        g_u.mViewDispose = FindMethod(c, "Dispose", 0);
        g_u.mViewIsGameView = FindMethod(c, "get_IsGameView", 0);
        g_u.mViewGetPivot = FindMethod(c, "get_CurvedWorldPivot", 0);
        g_u.mViewCurvedEnabled = FindMethod(c, "CurvedWorldEnabled", 0);
        g_u.mViewSetupCurved = FindMethod(c, "SetupCurvedWorld", 2);
        g_u.fViewCurvedProj = g_il2cpp.class_get_field_from_name(c, "m_curvedWorldProjMatrix");
        if (g_u.mViewGetPivot) g_u.viewPivotType = g_il2cpp.TypeName(g_il2cpp.method_get_return_type(g_u.mViewGetPivot));
        g_u.fViewType = g_il2cpp.class_get_field_from_name(c, "ViewType");
        g_u.fViewOwner = g_il2cpp.class_get_field_from_name(c, "m_owner");
        g_u.fViewCamera = g_il2cpp.class_get_field_from_name(c, "m_camera");
        g_u.fViewOutputRT = g_il2cpp.class_get_field_from_name(c, "m_CameraOutputRT");
        if (g_u.fViewOutputRT) g_u.viewOutputRTType = g_il2cpp.TypeName(g_il2cpp.field_get_type(g_u.fViewOutputRT));
        if (g_u.fViewType) rlog::Write("VIEW field ViewType type=%s", g_il2cpp.TypeName(g_il2cpp.field_get_type(g_u.fViewType)).c_str());
        if (g_u.fViewOwner) rlog::Write("VIEW field m_owner type=%s", g_il2cpp.TypeName(g_il2cpp.field_get_type(g_u.fViewOwner)).c_str());
        rlog::Write("VIEW m_CameraOutputRT type=%s, CurvedWorldPivot returns %s", g_u.viewOutputRTType.c_str(), g_u.viewPivotType.c_str());
        if (g_u.mViewCtor) rlog::Write("VIEW .ctor(%s, %s)", g_il2cpp.TypeName(g_il2cpp.method_get_param(g_u.mViewCtor, 0)).c_str(),
                                       g_il2cpp.TypeName(g_il2cpp.method_get_param(g_u.mViewCtor, 1)).c_str());
    }
    // Only the D3D11 output path makes captures capture-mode-1 compatible; the RenderTexture type check guards the blit.
    if (g_u.viewOutputRTType != "UnityEngine.RenderTexture") rlog::Write("VIEW m_CameraOutputRT is not a RenderTexture: capture mode 1 will be skipped");

    int dt = -1;
    if (InvokeRetValue(g_u.mSysGetDeviceType, nullptr, nullptr, dt)) g_deviceType.store(dt);
    g_isD3D11.store(dt == 2);
    rlog::Write("DEVICE graphicsDeviceType=%d (%s)", dt, dt == 2 ? "Direct3D 11" : dt == 18 ? "Direct3D 12 - VR needs -force-d3d11" : "other");

    rlog::Write("HOOKMAP ViewRender=%p ctor=%p IsGameView=%p Pivot=%p setTarget=%p CtxExec=%p GfxExec=%p GfxBlit=%p CmdBlit=%p IssuePlugin=%p Rtid=%p NativePtr=%p",
                g_u.mViewRender ? g_u.mViewRender->methodPointer : nullptr, g_u.mViewCtor ? g_u.mViewCtor->methodPointer : nullptr,
                g_u.mViewIsGameView ? g_u.mViewIsGameView->methodPointer : nullptr, g_u.mViewGetPivot ? g_u.mViewGetPivot->methodPointer : nullptr,
                g_u.mCamSetTargetTex ? g_u.mCamSetTargetTex->methodPointer : nullptr, g_u.mCtxExecCmd ? g_u.mCtxExecCmd->methodPointer : nullptr, g_u.mGfxExecCmd ? g_u.mGfxExecCmd->methodPointer : nullptr,
                g_u.mGfxBlitToRt ? g_u.mGfxBlitToRt->methodPointer : nullptr, g_u.mCmdBlitTex ? g_u.mCmdBlitTex->methodPointer : nullptr,
                g_u.mCmdIssuePlugin ? g_u.mCmdIssuePlugin->methodPointer : nullptr, (void*)g_u.mRtidFromTex, (void*)g_u.icallGetNativeTexPtr);

    // Hook the view's Render only if its parameters are exactly (ScriptableRenderContext, Camera, Camera)
    bool sigOk = false;
    if (const MethodInfo* m = g_u.mViewRender) {
        std::string p0 = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0));
        std::string p1 = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 1));
        std::string p2 = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 2));
        rlog::Write("VIEW Render(%s, %s, %s)", p0.c_str(), p1.c_str(), p2.c_str());
        sigOk = p0.find("ScriptableRenderContext") != std::string::npos && p1 == "UnityEngine.Camera" && p2 == "UnityEngine.Camera";
    }
    if (sigOk) {
        MH_STATUS st = MH_CreateHook(g_u.mViewRender->methodPointer, (void*)&Hook_ViewRender, (void**)&orig_ViewRender);
        if (st == MH_OK) st = MH_EnableHook(g_u.mViewRender->methodPointer);
        rlog::Write("HOOK MoonRenderPipelineView.Render status=%d", (int)st);
        // Curved world: hook only with integer/pointer-only signatures (safe pass-through)
        if (const MethodInfo* m = g_u.mViewCurvedEnabled) {
            std::string rt = g_il2cpp.TypeName(g_il2cpp.method_get_return_type(m));
            if (rt == "System.Boolean") {
                MH_STATUS s = MH_CreateHook(m->methodPointer, (void*)&Hook_ViewCurvedEnabled, (void**)&orig_ViewCurvedEnabled);
                if (s == MH_OK) s = MH_EnableHook(m->methodPointer);
                rlog::Write("HOOK MoonRenderPipelineView.CurvedWorldEnabled status=%d", (int)s);
            } else rlog::Write("HOOK CurvedWorldEnabled skipped: returns %s", rt.c_str());
        }
        if (const MethodInfo* m = g_u.mViewSetupCurved) {
            std::string p0 = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)), p1 = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 1));
            std::string projT = g_u.fViewCurvedProj ? g_il2cpp.TypeName(g_il2cpp.field_get_type(g_u.fViewCurvedProj)) : "-";
            rlog::Write("VIEW SetupCurvedWorld(%s, %s); m_curvedWorldProjMatrix is %s", p0.c_str(), p1.c_str(), projT.c_str());
            // x64: anything but float/double arrives in an integer register (bigger structs as a pointer), so pass-through is safe
            bool p0ok = !p0.empty() && p0 != "System.Single" && p0 != "System.Double";
            if (p1 == "System.Boolean" && projT == "UnityEngine.Matrix4x4" && p0ok) {
                MH_STATUS s = MH_CreateHook(m->methodPointer, (void*)&Hook_ViewSetupCurved, (void**)&orig_ViewSetupCurved);
                if (s == MH_OK) s = MH_EnableHook(m->methodPointer);
                rlog::Write("HOOK MoonRenderPipelineView.SetupCurvedWorld status=%d", (int)s);
            } else rlog::Write("HOOK SetupCurvedWorld skipped (signature not safe to pass through) - curved fix off, use \"curved 0\"");
        }
    } else {
        rlog::Write("HOOK MoonRenderPipelineView.Render could NOT be hooked (missing or unexpected parameters) - mod stays flat");
        g_statusLine = "render hook not found (game update?)";
    }

    if (HMODULE hXi = GetModuleHandleA("xinput1_4.dll")) {
        if (void* fn = (void*)GetProcAddress(hXi, "XInputGetState")) {
            if (MH_CreateHook(fn, (void*)&Hook_XInput14, (void**)&orig_XInput14) == MH_OK) {
                MH_EnableHook(fn);
                g_menu.SetRawXInputFn((void*)orig_XInput14);
                rlog::Write("HOOK xinput1_4.dll!XInputGetState in place");
            }
        }
    } else {
        rlog::Write("INPUT xinput1_4.dll not loaded yet: the panel reads XInput directly, the game is not blocked while it is open");
    }

    // Trace hooks (record only while a trace runs)
    {
        Il2CppClass* cShader = Core("UnityEngine", "Shader");
        g_mPropToId = cShader ? FindMethod(cShader, "PropertyToID", 1, "System.String") : nullptr;
        auto findIdPair = [&](Il2CppClass* k, const char* name, const char* p1) -> const MethodInfo* {
            if (!k) return nullptr;
            void* it = nullptr;
            while (const MethodInfo* m = g_il2cpp.class_get_methods(k, &it)) {
                const char* mn = g_il2cpp.method_get_name(m);
                if (mn && strcmp(mn, name) == 0 && g_il2cpp.method_get_param_count(m) == 2 &&
                    g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)) == "System.Int32" &&
                    g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 1)) == p1) return m;
            }
            return nullptr;
        };
        struct H { const char* n; const MethodInfo* m; void* det; void** orig; } hs[] = {
            { "Shader.SetGlobalVector", findIdPair(cShader, "SetGlobalVector", "UnityEngine.Vector4"), (void*)&Hook_SGV, (void**)&orig_SGV },
            { "Shader.SetGlobalMatrix", findIdPair(cShader, "SetGlobalMatrix", "UnityEngine.Matrix4x4"), (void*)&Hook_SGM, (void**)&orig_SGM },
            { "CommandBuffer.SetGlobalVector", findIdPair(g_u.cCommandBuffer, "SetGlobalVector", "UnityEngine.Vector4"), (void*)&Hook_CSGV, (void**)&orig_CSGV },
            { "CommandBuffer.SetGlobalMatrix", findIdPair(g_u.cCommandBuffer, "SetGlobalMatrix", "UnityEngine.Matrix4x4"), (void*)&Hook_CSGM, (void**)&orig_CSGM },
        };
        for (auto& h : hs) {
            if (!h.m || !h.m->methodPointer) { rlog::Write("TRACE hook %s MISSING", h.n); continue; }
            MH_STATUS s = MH_CreateHook(h.m->methodPointer, h.det, h.orig);
            if (s == MH_OK) s = MH_EnableHook(h.m->methodPointer);
            rlog::Write("TRACE hook %s status=%d", h.n, (int)s);
        }
        rlog::Write("TRACE PropertyToID %s", g_mPropToId ? "found" : "MISSING");
    }

    // Startup probes (one-off, cheap): class layouts the next build depends on
    DumpClass("MoonRenderPipelineViewTypeGroup");
    rlog::Write("READY NrtwVR %s active", NRTWVR_VERSION);
}

il2cpp::fn_runtime_invoke orig_il2cpp_runtime_invoke = nullptr;
// The set-up asks Unity for the graphics device, which only the main thread may do: on a pool worker Unity ends the process
// ("Graphics device is null", crash dump 2026-12-23, a start 3 s slower than usual). Main thread = the process's oldest thread.
static DWORD MainThreadId() {
    static DWORD id = [] {
        DWORD best = 0; ULONGLONG bestT = ~0ULL; const DWORD pid = GetCurrentProcessId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{}; te.dwSize = sizeof te;
        if (snap != INVALID_HANDLE_VALUE) {
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
                if (te.th32OwnerProcessID != pid) continue;
                HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                if (!h) continue;
                FILETIME c, e, k, u;
                if (GetThreadTimes(h, &c, &e, &k, &u)) { ULONGLONG t = (ULONGLONG(c.dwHighDateTime) << 32) | c.dwLowDateTime; if (t < bestT) { bestT = t; best = te.th32ThreadID; } }
                CloseHandle(h);
            }
            CloseHandle(snap);
        }
        rlog::Write("MAIN thread %lu", best);
        return best;
    }();
    return id;
}

static Il2CppObject* Hook_il2cpp_runtime_invoke(const MethodInfo* method, void* obj, void** params, Il2CppObject** exc) {
    Il2CppObject* res = orig_il2cpp_runtime_invoke(method, obj, params, exc);
    static DWORD lastTry = 0;
    if (!g_il2cppReady.load(std::memory_order_relaxed) && GetCurrentThreadId() == MainThreadId() && GetTickCount() - lastTry > 250 && g_il2cpp.FindImage("UnityEngine.CoreModule.dll")) {
        lastTry = GetTickCount();
        if (g_il2cpp.FindClassAnywhere(nullptr, "MoonRenderPipelineView")) {
            bool expected = false;
            if (g_initStarted.compare_exchange_strong(expected, true)) {
                rlog::Write("IL2CPP ready after %.2f s", (GetTickCount() - g_startTick) / 1000.0);
                g_il2cpp.runtime_invoke = orig_il2cpp_runtime_invoke;
                ResolveAndHookAll();
                HookBackgroundPad();
                g_il2cppReady.store(true, std::memory_order_release);
            }
        }
    }
    return res;
}

static DWORD WINAPI InitThread(LPVOID) {
    g_startTick = GetTickCount();
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(g_self, buf, MAX_PATH);
    std::string p(buf);
    size_t sl = p.find_last_of("\\/");
    g_modDir = (sl == std::string::npos) ? "." : p.substr(0, sl);
    g_captureDir = g_modDir + "\\captures";
    g_cmdPath = g_modDir + "\\command.txt";
    g_iniPath = g_modDir + (GetEnvironmentVariableA("NRTWVR_SIM", nullptr, 0) ? "\\NrtwVR_sim.ini" : "\\NrtwVR.ini");   // tests never touch the player's settings

    rlog::Init(g_modDir, "NrtwVR.log");
    rlog::Write("NrtwVR %s (build %s %s)", NRTWVR_VERSION, __DATE__, __TIME__);
    if (const char* cl = GetCommandLineA()) rlog::Write("CMDLINE %s", cl);

    g_cfg.Load(g_iniPath);
    if (const char* cl = GetCommandLineA()) {
        if (strstr(cl, "-novr")) { g_cfg.autoStart = false; g_vrEnabled.store(false); rlog::Write("CMDLINE -novr: VR off for this session"); }
    }

    VrMenuCallbacks cbs;
    cbs.onConfigChanged = [](const VrConfig& nc) { { std::lock_guard<std::mutex> lk(g_cfgMtx); g_cfg = nc; } g_xr.UpdateConfig(nc); };
    cbs.onRecenter = []() { g_xr.RequestRecenter(); };
    cbs.onSaveConfig = []() { VrConfig c; { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; } c.Save(g_iniPath); };
    cbs.onRunEyeCheck = []() { std::lock_guard<std::mutex> lk(g_diagMtx); g_diagJob = { DiagJobKind::EyeCheck, 8, 0.0f, "menu_eyecheck" }; };
    cbs.onSaveStereoShot = []() { CreateDirectoryA(g_captureDir.c_str(), nullptr); g_xr.RequestEyeDump(g_captureDir + "\\xrshot"); };
    cbs.onTest = [](int which, int v) { g_testAsk.store(which << 8 | v); };
    cbs.testValue = [](int which) { return TestValue(which); };
    cbs.onMenuOpenChanged = [](bool isOpen) { g_menuBlocksGame.store(isOpen); g_menuPauseTarget.store(isOpen); g_wantMenuPauseApply.store(true); };
    cbs.statusLine = []() { return g_vrPairs > 0 ? std::string("running") : g_statusLine; };
    g_menu.Init(g_cfg, std::move(cbs));

    MH_Initialize();
    nrtw::testrun::init();
    HookDxgiPresent();
    HMODULE hGame = nullptr;
    for (int i = 0; i < 600 && !hGame; i++) { hGame = GetModuleHandleA("GameAssembly.dll"); if (!hGame) Sleep(50); }
    if (!hGame || !g_il2cpp.Init(hGame)) { rlog::Write("ERROR GameAssembly.dll init failed"); return 0; }
    MH_STATUS st = MH_CreateHook((void*)g_il2cpp.runtime_invoke, (void*)&Hook_il2cpp_runtime_invoke, (void**)&orig_il2cpp_runtime_invoke);
    if (st == MH_OK) st = MH_EnableHook((void*)g_il2cpp.runtime_invoke);
    rlog::Write("HOOK il2cpp_runtime_invoke status=%d (class lookups: %s)", (int)st, g_il2cpp.image_get_class ? "all images" : "MISSING image_get_class");
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hinst;
        DisableThreadLibraryCalls(hinst);
        HANDLE th = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_xr.Stop();
        g_menu.Shutdown();
        rlog::Close();
    }
    return TRUE;
}
