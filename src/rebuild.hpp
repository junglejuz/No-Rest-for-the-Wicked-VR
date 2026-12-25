#pragma once
// STEREO REBUILD - one eye drawn per frame, the other rebuilt from it (references/Framework/Stereo Reconstruction: Stereo_Recon_v2 +
// Invisible_Infill; notes/STEREO_REBUILD_READING.md; PLAN.md "STEREO REBUILD"). This file knows Direct3D 11 only, no game: tools/test_rebuild.cpp
// runs it on a ray-traced scene with a known answer. rebuild_live.hpp is the part that needs the game. The rebuild itself: src/recon (GPL-3.0).
//   1. when DLSS runs for the drawn eye: keep its depth; split the game's motion vectors into camera and OBJECT motion (the game's object part
//      covers one frame, this eye's last picture is two frames old: the object part is stretched to match before DLSS reads it).
//   2. at Present: finished picture + depth -> the other eye.
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "log.h"
#include "recon/recon.h"

struct ID3D12Resource;
namespace rb {

struct Job {                     // one drawn eye, written by the game's main thread right after the eye was recorded
    uint64_t id = 0;
    int eye = 0;                 // 0 left, 1 right
    int age = 1;                 // frames since this eye was drawn before
    double V[16]{}, P[16]{};     // Unity layout = row-vector layout: world -> view, and the graphics card's lens without the sub-pixel nudge
    double VP[16]{}, prevVP[16]{};
    double off[2][3]{};          // both eyes' place, in view axes (right, up, back), game units
    float jx = 0, jy = 0;        // the nudge handed to DLSS, pixels (only to find the DLSS call that belongs to this eye)
    double ju = 0, jv = 0;       // the same nudge as the picture's shift in uv, from the two lenses the game drew with
    bool fresh = false;          // this eye was not drawn lately: nothing older may be used
    bool rebuild = false;        // the other eye is to be rebuilt from this one
    bool check = false;          // both eyes were drawn: compare the rebuilt one with the real one
};

// NVIDIA's parameter list, only its call table (NGX SDK nvsdk_ngx_params.h: same functions, same order)
struct NgxParams {
    virtual void Set(const char*, unsigned long long) = 0; virtual void Set(const char*, float) = 0; virtual void Set(const char*, double) = 0;
    virtual void Set(const char*, unsigned int) = 0; virtual void Set(const char*, int) = 0; virtual void Set(const char*, ID3D11Resource*) = 0;
    virtual void Set(const char*, struct ID3D12Resource*) = 0; virtual void Set(const char*, void*) = 0;
    virtual int Get(const char*, unsigned long long*) const = 0; virtual int Get(const char*, float*) const = 0; virtual int Get(const char*, double*) const = 0;
    virtual int Get(const char*, unsigned int*) const = 0; virtual int Get(const char*, int*) const = 0; virtual int Get(const char*, ID3D11Resource**) const = 0;
    virtual int Get(const char*, struct ID3D12Resource**) const = 0; virtual int Get(const char*, void**) const = 0;
    virtual void Reset() = 0;
};

inline std::atomic<bool> objFix{true};       // stretch the object part of the motion vectors
inline std::atomic<int> ready{0};            // 0 not started, 1 shaders being built, 2 ready, -1 failed
inline std::atomic<uint64_t> evals{0}, matched{0}, unmatched{0}, rebuilt{0}, failed{0}, usable{0};   // usable = depth and motion of that eye could be read
inline std::atomic<DWORD> lastEval{0};
inline std::atomic<float> movingShare{0}, checkDiff{-1};
inline std::atomic<bool> trust{true};
inline std::mutex mtx; inline std::vector<Job> jobs;
inline char why[160] = "";                   // last reason for a refused rebuild (render thread)

template <class T> void Drop(T*& p) { if (p) { p->Release(); p = nullptr; } }
inline bool Fail(const char* w) { if (strcmp(w, why)) { strncpy_s(why, w, _TRUNCATE); static int n = 0; if (n++ < 40) rlog::Write("REBUILD refused: %s", w); } return false; }

inline void Push(const Job& j) { std::lock_guard<std::mutex> l(mtx); jobs.push_back(j); while (jobs.size() > 12) jobs.erase(jobs.begin()); }

inline void Mul(const double a[16], const double b[16], double o[16]) { for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { double v = 0; for (int k = 0; k < 4; k++) v += a[i * 4 + k] * b[k * 4 + j]; o[i * 4 + j] = v; } }
inline bool Inv(const double m[16], double o[16]) {
    double a[4][8];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i ? 1.0 : 0.0);
    for (int c = 0; c < 4; c++) {
        int p = c; for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-30) return false;
        if (p != c) for (int j = 0; j < 8; j++) std::swap(a[c][j], a[p][j]);
        const double d = a[c][c]; for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { const double f = a[r][c]; for (int j = 0; j < 8; j++) a[r][j] -= f * a[c][j]; }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i][j + 4];
    return true;
}

static const char kSplit[] = R"H(
#pragma pack_matrix(row_major)
Texture2D<float> Depth : register(t0); Texture2D<float4> Motion : register(t1);
RWTexture2D<float> DepthOut : register(u0); RWTexture2D<float2> Obj : register(u1); RWTexture2D<float2> MotionOut : register(u2); RWByteAddressBuffer Cnt : register(u3);
cbuffer C : register(b0) { float4x4 NowToPrev; float4 Sz; int4 Base; float4 K; float4 J; };  // Sz w h 1/w 1/h | Base depth xy, motion xy | K uv per stored unit xy, extra frames, on | J nudge in ndc xy
[numthreads(8, 8, 1)] void main(uint3 t : SV_DispatchThreadID) {
    if (t.x >= (uint)Sz.x || t.y >= (uint)Sz.y) return;
    int2 p = int2(t.xy);
    float d = Depth.Load(int3(p + Base.xy, 0));
    float2 raw = Motion.Load(int3(p + Base.zw, 0)).xy;
    DepthOut[p] = d;
    float2 ndc = (float2(p) + 0.5) * Sz.zw * float2(2, -2) + float2(-1, 1) - J.xy;     // where this point sits without the nudge
    float4 q = mul(float4(ndc, d, 1), NowToPrev);
    float2 cam = q.w * sign(q.w) > 1e-12 ? (ndc - q.xy / q.w) * float2(0.5, -0.5) : 0;   // now - before, uv, camera alone
    float2 o = raw * K.xy - cam;
    float px = length(o * Sz.xy);
    o = d > 0 ? o * smoothstep(0.35, 0.8, px) : 0;
    Obj[p] = K.w > 0.5 ? o : 0;
    MotionOut[p + Base.zw] = K.w > 0.5 ? raw + o * K.z / K.xy : raw;
    if (((p.x | p.y) & 7) == 0 && d > 0) { uint x; Cnt.InterlockedAdd(0, 1, x); if (px > 0.8) Cnt.InterlockedAdd(4, 1, x); }
}
)H";

struct Eye {
    ID3D11Texture2D *depth = nullptr, *obj = nullptr, *pic = nullptr;
    ID3D11UnorderedAccessView *depthU = nullptr, *objU = nullptr; ID3D11ShaderResourceView* objS = nullptr;
    UINT rw = 0, rh = 0, w = 0, h = 0; uint64_t id = 0; double ju = 0, jv = 0; bool moving = false;
};
inline Eye eyes[2];
inline ID3D11Device* dev = nullptr; inline ID3D11ComputeShader* split = nullptr; inline ID3D11Buffer *cb = nullptr, *cnt = nullptr, *stage = nullptr; inline ID3D11UnorderedAccessView* cntU = nullptr;
inline ID3D11Texture2D* mvOut = nullptr; inline ID3D11UnorderedAccessView* mvOutU = nullptr; inline UINT mvW = 0, mvH = 0;
inline ID3DDeviceContextState* clean = nullptr;
inline int stageAge = 0; inline int distrust = 0;

// shaders and small buffers; runs on a thread of its own so that switching the option on does not freeze the game
inline bool Build(ID3D11Device* d) {
    ID3DBlob *b = nullptr, *e = nullptr;
    if (FAILED(D3DCompile(kSplit, sizeof(kSplit) - 1, "split", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e))) { rlog::Write("REBUILD motion shader FAILED: %s", e ? (char*)e->GetBufferPointer() : "?"); Drop(e); return false; }
    Drop(e);
    bool ok = SUCCEEDED(d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &split)); b->Release();
    D3D11_BUFFER_DESC bd{ 128, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; ok = ok && SUCCEEDED(d->CreateBuffer(&bd, nullptr, &cb));
    D3D11_BUFFER_DESC cd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS }; ok = ok && SUCCEEDED(d->CreateBuffer(&cd, nullptr, &cnt));
    D3D11_BUFFER_DESC sd{ 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ }; ok = ok && SUCCEEDED(d->CreateBuffer(&sd, nullptr, &stage));
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{}; ud.Format = DXGI_FORMAT_R32_TYPELESS; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = 4; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    ok = ok && SUCCEEDED(d->CreateUnorderedAccessView(cnt, &ud, &cntU));
    ID3D11Device1* d1 = nullptr; if (ok && SUCCEEDED(d->QueryInterface(__uuidof(ID3D11Device1), (void**)&d1))) { const D3D_FEATURE_LEVEL fl = d->GetFeatureLevel(); d1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &clean); d1->Release(); }
    static const char* set[] = { "recon depthrev 1", "recon preset 2", "recon objmove 1", "recon edgehist 1", "recon subcell 1", "recon dejit 1", "recon hidnear 1", "recon land 75", "recon unitm 1", "recon nearcm 600", "recon lf 0" };
    for (const char* c : set) vrc_recon_cmd(c);   // the close-up set of the Valhalla mod; nearcm: this camera stands metres away. lf: matches shine that differs between the eyes, at 13 m there is none and it smeared moving figures (test_rebuild)
    return ok && clean && vrc_recon_prepare(d);
}
inline void Prepare(ID3D11Device* d, bool wait = false) {
    int none = 0; if (!d || !ready.compare_exchange_strong(none, 1)) return;
    dev = d; d->AddRef();
    std::thread t([d] { const bool ok = Build(d); if (ok) vrc_recon_set(1); rlog::Write("REBUILD shaders %s", ok ? "ready" : "FAILED - the option stays off"); ready.store(ok ? 2 : -1); });
    if (wait) t.join(); else t.detach();
}
inline bool Tex(UINT w, UINT h, DXGI_FORMAT f, UINT bind, ID3D11Texture2D** o) { D3D11_TEXTURE2D_DESC t{ w, h, 1, 1, f, { 1, 0 }, D3D11_USAGE_DEFAULT, bind }; return SUCCEEDED(dev->CreateTexture2D(&t, nullptr, o)); }
inline DXGI_FORMAT DepthView(DXGI_FORMAT f) {
    switch (f) { case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                 case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT; case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM; default: return DXGI_FORMAT_UNKNOWN; }
}
// The game's motion picture has no fixed type (33): a view must name one, or the card refuses it (H8: every picture was refused, 80 -> 25 per second).
inline DXGI_FORMAT MotionView(DXGI_FORMAT f) { return f == DXGI_FORMAT_R16G16_TYPELESS ? DXGI_FORMAT_R16G16_FLOAT : f == DXGI_FORMAT_R16G16B16A16_TYPELESS ? DXGI_FORMAT_R16G16B16A16_FLOAT : f == DXGI_FORMAT_R32G32_TYPELESS ? DXGI_FORMAT_R32G32_FLOAT : f; }
struct Clean {   // our own set of bindings while we work, the game's back afterwards
    ID3D11DeviceContext1* c1 = nullptr; ID3DDeviceContextState* was = nullptr;
    explicit Clean(ID3D11DeviceContext* c) { if (SUCCEEDED(c->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&c1))) c1->SwapDeviceContextState(clean, &was); }
    ~Clean() { if (c1) { c1->ClearState(); c1->SwapDeviceContextState(was, nullptr); Drop(was); c1->Release(); } }
};

struct Inputs { ID3D11Texture2D *depth = nullptr, *motion = nullptr; UINT rw = 0, rh = 0; int db[2]{}, mb[2]{}; float kx = 1, ky = 1; };   // k: stored motion x k = now - before in uv

// step 1. Returns the motion texture DLSS should read, or null (= the game's own).
inline ID3D11Texture2D* Split(ID3D11DeviceContext* c, const Job& j, const Inputs& in) {
    Eye& e = eyes[j.eye]; e.id = 0;
    D3D11_TEXTURE2D_DESC dd{}, md{}; in.depth->GetDesc(&dd); in.motion->GetDesc(&md);
    const DXGI_FORMAT df = DepthView(dd.Format);
    if (df == DXGI_FORMAT_UNKNOWN || !(dd.BindFlags & D3D11_BIND_SHADER_RESOURCE) || dd.SampleDesc.Count != 1) { static int n = 0; if (n++ < 3) rlog::Write("REBUILD depth format %d bind %x not readable", (int)dd.Format, dd.BindFlags); Fail("the game's depth cannot be read"); return nullptr; }
    if (!in.rw || !in.rh || in.db[0] + in.rw > dd.Width || in.db[1] + in.rh > dd.Height || in.mb[0] + in.rw > md.Width || in.mb[1] + in.rh > md.Height) { Fail("the drawn area does not fit the depth or motion picture"); return nullptr; }
    if (e.rw != in.rw || e.rh != in.rh) {
        vrc_recon_forget(); vrc_recon_object_motion(nullptr);
        Drop(e.depth); Drop(e.depthU); Drop(e.obj); Drop(e.objU); Drop(e.objS); e.rw = e.rh = 0;
        if (!Tex(in.rw, in.rh, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &e.depth) || !Tex(in.rw, in.rh, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &e.obj) ||
            FAILED(dev->CreateUnorderedAccessView(e.depth, nullptr, &e.depthU)) || FAILED(dev->CreateUnorderedAccessView(e.obj, nullptr, &e.objU)) || FAILED(dev->CreateShaderResourceView(e.obj, nullptr, &e.objS))) { Fail("no memory for the depth copy"); return nullptr; }
        e.rw = in.rw; e.rh = in.rh;
        rlog::Write("REBUILD eye %d drawn %ux%u, depth format %d (%ux%u), motion format %d (%ux%u), motion scale %.3f %.3f", j.eye, in.rw, in.rh, (int)dd.Format, dd.Width, dd.Height, (int)md.Format, md.Width, md.Height, in.kx, in.ky);
    }
    if (mvW != md.Width || mvH != md.Height) {
        Drop(mvOutU); Drop(mvOut); mvW = mvH = 0;
        if (!Tex(md.Width, md.Height, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &mvOut) || FAILED(dev->CreateUnorderedAccessView(mvOut, nullptr, &mvOutU))) { Fail("no memory for the motion picture"); return nullptr; }
        mvW = md.Width; mvH = md.Height;
    }
    double inv[16], np[16]; if (!Inv(j.VP, inv)) { Fail("camera matrix not usable"); return nullptr; }
    Mul(inv, j.prevVP, np);
    ID3D11ShaderResourceView* s[2]{}; D3D11_SHADER_RESOURCE_VIEW_DESC v{}; v.Format = df; v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1; auto vm = v; vm.Format = MotionView(md.Format);
    if (FAILED(dev->CreateShaderResourceView(in.depth, &v, &s[0])) || FAILED(dev->CreateShaderResourceView(in.motion, &vm, &s[1]))) { Drop(s[0]); Drop(s[1]); Fail("the game's motion picture cannot be read"); return nullptr; }
    e.ju = j.ju; e.jv = j.jv;
    struct { float m[16]; float sz[4]; int base[4]; float k[4]; float jit[4]; } k{};
    for (int i = 0; i < 16; i++) k.m[i] = (float)np[i];
    k.sz[0] = (float)in.rw; k.sz[1] = (float)in.rh; k.sz[2] = 1.0f / in.rw; k.sz[3] = 1.0f / in.rh;
    k.base[0] = in.db[0]; k.base[1] = in.db[1]; k.base[2] = in.mb[0]; k.base[3] = in.mb[1];
    const bool on = objFix.load() && trust.load() && !j.fresh;
    k.k[0] = in.kx; k.k[1] = in.ky; k.k[2] = (float)(j.age - 1); k.k[3] = on ? 1.0f : 0.0f;
    k.jit[0] = (float)(e.ju * 2); k.jit[1] = (float)(e.jv * -2);
    {
        Clean st(c);
        if (stageAge > 0 && ++stageAge > 4) {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(c->Map(stage, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
                const uint32_t* q = (const uint32_t*)m.pData; const float share = q[0] ? 100.0f * q[1] / q[0] : 0; c->Unmap(stage, 0); stageAge = 0; movingShare.store(share);
                // most of the world "moving by itself" = our idea of the camera motion is wrong for this moment: use the game's vectors untouched
                if (share > 45.0f) { if (distrust == 0) { static int n = 0; if (n++ < 20) rlog::Write("REBUILD object motion not trusted: %.0f %% of the picture moves by itself", share); } distrust = 12; } else if (distrust > 0) distrust--;
                trust.store(distrust == 0);
            }
        }
        const UINT z[4]{}; const bool count = stageAge == 0; if (count) c->ClearUnorderedAccessViewUint(cntU, z);
        c->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
        ID3D11UnorderedAccessView* u[4] = { e.depthU, e.objU, mvOutU, cntU };
        c->CSSetShader(split, nullptr, 0); c->CSSetConstantBuffers(0, 1, &cb); c->CSSetShaderResources(0, 2, s); c->CSSetUnorderedAccessViews(0, 4, u, nullptr);
        c->Dispatch((in.rw + 7) / 8, (in.rh + 7) / 8, 1);
        ID3D11UnorderedAccessView* nu[4]{}; c->CSSetUnorderedAccessViews(0, 4, nu, nullptr);
        if (count) { c->CopyResource(stage, cnt); stageAge = 1; }
    }
    Drop(s[0]); Drop(s[1]);
    e.id = j.id; e.moving = on;
    return on && j.age > 1 ? mvOut : nullptr;
}

// the DLSS call of the game, on its render thread. `run` = the real call.
template <class Run> int Evaluate(ID3D11DeviceContext* c, NgxParams* p, Run run) {
    evals++; lastEval.store(GetTickCount());
    if (ready.load() != 2 || !c || !p) return run();
    float jx = 0, jy = 0; p->Get("Jitter.Offset.X", &jx); p->Get("Jitter.Offset.Y", &jy);
    Job j; bool have = false;
    {
        std::lock_guard<std::mutex> l(mtx);
        for (size_t i = 0; i < jobs.size() && !have; i++) if (fabsf(fabsf(jobs[i].jx) - fabsf(jx)) < 0.004f && fabsf(fabsf(jobs[i].jy) - fabsf(jy)) < 0.004f) { j = jobs[i]; have = true; jobs.erase(jobs.begin(), jobs.begin() + i + 1); }
        if (!have && !jobs.empty()) { unmatched++; static int n = 0; if (n++ < 8) rlog::Write("REBUILD a DLSS call matches no drawn eye: nudge %.4f %.4f, waiting eye has %.4f %.4f", jx, jy, jobs[0].jx, jobs[0].jy); }
    }
    if (!have) return run();
    matched++;
    ID3D11Resource *dr = nullptr, *mr = nullptr; p->Get("Depth", &dr); p->Get("MotionVectors", &mr);
    if (!dr) { void* v = nullptr; p->Get("Depth", &v); dr = (ID3D11Resource*)v; } if (!mr) { void* v = nullptr; p->Get("MotionVectors", &v); mr = (ID3D11Resource*)v; }
    Inputs in; float sx = 0, sy = 0; p->Get("MV.Scale.X", &sx); p->Get("MV.Scale.Y", &sy);
    p->Get("DLSS.Render.Subrect.Dimensions.Width", &in.rw); p->Get("DLSS.Render.Subrect.Dimensions.Height", &in.rh);
    unsigned b[4]{}; p->Get("DLSS.Input.Depth.Subrect.Base.X", &b[0]); p->Get("DLSS.Input.Depth.Subrect.Base.Y", &b[1]); p->Get("DLSS.Input.MV.Subrect.Base.X", &b[2]); p->Get("DLSS.Input.MV.Subrect.Base.Y", &b[3]);
    in.db[0] = (int)b[0]; in.db[1] = (int)b[1]; in.mb[0] = (int)b[2]; in.mb[1] = (int)b[3];
    ID3D11Texture2D* swap = nullptr;
    if (!dr || !mr || !in.rw || !in.rh || !sx || !sy) { static int n = 0; if (n++ < 3) rlog::Write("REBUILD DLSS call without depth %p, motion %p, size %ux%u or scale %.1f %.1f", dr, mr, in.rw, in.rh, sx, sy); Fail("DLSS was called without depth or motion"); }
    else if (SUCCEEDED(dr->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&in.depth)) && SUCCEEDED(mr->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&in.motion))) {
        in.kx = -sx / (float)in.rw; in.ky = -sy / (float)in.rh;   // DLSS wants now -> before in pixels
        swap = Split(c, j, in); if (eyes[j.eye].id == j.id) usable++;
    }
    Drop(in.depth); Drop(in.motion);
    if (swap) p->Set("MotionVectors", (ID3D11Resource*)swap);
    const int r = run();
    if (swap) p->Set("MotionVectors", mr);
    return r;
}

// reversed graphics-card lens -> the standard one the rebuild wants (it reads the depth as 1 - d)
inline void Standard(const double P[16], float o[16]) { for (int i = 0; i < 16; i++) o[i] = (float)P[i]; for (int r = 0; r < 4; r++) o[r * 4 + 2] = (float)(P[r * 4 + 3] - P[r * 4 + 2]); }

inline bool Read(ID3D11DeviceContext* c, ID3D11Texture2D* t, std::vector<uint8_t>& o) {
    D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); const UINT w = d.Width, h = d.Height; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.MipLevels = 1;
    ID3D11Texture2D* s = nullptr; if (FAILED(dev->CreateTexture2D(&d, nullptr, &s))) return false;
    c->CopySubresourceRegion(s, 0, 0, 0, 0, t, 0, nullptr); D3D11_MAPPED_SUBRESOURCE m{}; const bool ok = SUCCEEDED(c->Map(s, 0, D3D11_MAP_READ, 0, &m));
    if (ok) { o.resize((size_t)w * h * 4); for (UINT y = 0; y < h; y++) memcpy(&o[(size_t)y * w * 4], (uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4); c->Unmap(s, 0); }
    s->Release(); return ok;
}
inline void Bmp(const std::string& path, const uint8_t* a, UINT w, UINT h, int mode, const uint8_t* b) {   // mode 0 picture a, 1 difference a - b x 6; bottom row first = the right way up for this game
    FILE* f = nullptr; if (fopen_s(&f, path.c_str(), "wb") || !f) return;
    const UINT row = (w * 3 + 3) & ~3u; BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{}; fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + row * h;
    ih.biSize = sizeof ih; ih.biWidth = (LONG)w; ih.biHeight = (LONG)h; ih.biPlanes = 1; ih.biBitCount = 24; fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
    std::vector<uint8_t> l(row, 0);
    for (UINT y = 0; y < h; y++) { for (UINT x = 0; x < w; x++) for (int k = 0; k < 3; k++) { const size_t i = ((size_t)y * w + x) * 4 + (2 - k); l[x * 3 + k] = mode ? (uint8_t)min(255, abs((int)a[i] - (int)b[i]) * 6) : a[i]; } fwrite(l.data(), row, 1, f); }
    fclose(f);
}

// step 2, at Present, before the pair goes to the headset. tex = both eyes' finished pictures; the other eye's is overwritten.
// False = this pair is not usable (the caller keeps showing the previous one).
inline bool Rebuild(ID3D11DeviceContext* c, const Job& j, ID3D11Texture2D* const tex[2], const std::string& dir) {
    if (ready.load() != 2) return Fail("shaders not ready");
    Eye& e = eyes[j.eye]; const int o = j.eye ^ 1;
    if (e.id != j.id) return Fail("DLSS did not run for the drawn eye") ;
    D3D11_TEXTURE2D_DESC td{}; tex[j.eye]->GetDesc(&td);
    if (td.SampleDesc.Count != 1 || (td.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && td.Format != DXGI_FORMAT_R8G8B8A8_UNORM && td.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return Fail("the eye picture has an unknown format");
    if (e.w != td.Width || e.h != td.Height) { vrc_recon_forget(); Drop(e.pic); e.w = e.h = 0; if (!Tex(td.Width, td.Height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, &e.pic)) return Fail("no memory for the picture copy"); e.w = td.Width; e.h = td.Height; }
    c->CopySubresourceRegion(e.pic, 0, 0, 0, 0, tex[j.eye], 0, nullptr);
    if (j.fresh) vrc_recon_forget();
    // places are kilometres from the world's middle: count them from a spot near the camera, or the two eyes' small distance drowns in rounding
    static double at[3] = { 1e30, 0, 0 }; double cam[3]; for (int k = 0; k < 3; k++) cam[k] = -(j.V[12] * j.V[k * 4] + j.V[13] * j.V[k * 4 + 1] + j.V[14] * j.V[k * 4 + 2]);
    if (fabs(cam[0] - at[0]) + fabs(cam[1] - at[1]) + fabs(cam[2] - at[2]) > 100) { memcpy(at, cam, sizeof at); vrc_recon_forget(); }
    float V[16], Vo[16], P[16], PJ[16]; for (int i = 0; i < 16; i++) V[i] = Vo[i] = (float)j.V[i];
    for (int k = 0; k < 3; k++) { const double t = j.V[12 + k] + at[0] * j.V[k] + at[1] * j.V[4 + k] + at[2] * j.V[8 + k]; V[12 + k] = (float)t; Vo[12 + k] = (float)(t + j.off[j.eye][k] - j.off[o][k]); }
    Standard(j.P, P); memcpy(PJ, P, sizeof PJ);
    PJ[8] += (float)(e.ju * 2) * P[11]; PJ[9] += (float)(e.jv * -2) * P[11];
    vrc_recon_set_render_size(j.eye, e.rw, e.rh);
    vrc_recon_object_motion(e.moving ? e.objS : nullptr);
    ID3D11Texture2D* out = nullptr;
    if (!vrc_recon_build_post(c, j.eye, e.pic, e.depth, V, PJ, P, Vo, P, &out) || !out) return Fail("the rebuild did not run");
    if (j.check) {   // both were drawn: how close is the rebuilt eye to the real one?
        std::vector<uint8_t> a, b, g; double s = 0; size_t bad = 0;
        if (!dir.empty()) CreateDirectoryA(dir.c_str(), nullptr);
        if (Read(c, out, a) && Read(c, tex[o], b) && Read(c, e.pic, g)) {
            const size_t n = (size_t)td.Width * td.Height; double same = 0;
            for (size_t i = 0; i < n; i++) { const int d = abs(a[i * 4] - b[i * 4]) + abs(a[i * 4 + 1] - b[i * 4 + 1]) + abs(a[i * 4 + 2] - b[i * 4 + 2]); s += d / 3.0; if (d > 72) bad++; same += (abs(g[i * 4] - b[i * 4]) + abs(g[i * 4 + 1] - b[i * 4 + 1]) + abs(g[i * 4 + 2] - b[i * 4 + 2])) / 3.0; }
            checkDiff.store((float)(s / n)); static int num = 0; char t[64]; snprintf(t, sizeof t, "\\rebuildcheck_%02d_", ++num);
            Bmp(dir + t + "rebuilt.bmp", a.data(), td.Width, td.Height, 0, nullptr); Bmp(dir + t + "real.bmp", b.data(), td.Width, td.Height, 0, nullptr); Bmp(dir + t + "difference.bmp", a.data(), td.Width, td.Height, 1, b.data());
            rlog::Write("REBUILDCHECK %d: %s eye rebuilt against really drawn: difference %.2f of 255, %.2f %% of pixels clearly wrong (without the rebuild, the drawn eye shown to both: %.2f)", num, o ? "right" : "left", s / n, 100.0 * bad / n, same / n);
        }
    } else c->CopySubresourceRegion(tex[o], 0, 0, 0, 0, out, 0, nullptr);
    rebuilt++;
    return true;
}
}
