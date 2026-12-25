// Stereo Rebuild on a scene with a known answer: a ray-traced stage seen through this game's kind of lens (narrow, far away, reversed depth,
// upside-down pictures, places kilometres from the middle), a running figure, a moving camera and head. Eyes take turns exactly as in the
// game; the same code as in the mod makes the other eye; the true other eye is the answer. Also checks what DLSS is handed.
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <map>
#include <array>
#include "../src/rebuild.hpp"
static const char kScene[] = R"H(
#pragma pack_matrix(row_major)
cbuffer S : register(b0) { float4x4 InvVP; float4x4 VP; float4x4 Prev; float4 Eye; float4 Sz; float4 Move; };   // Sz w h nudge xy(px); Move.x figure now, .y figure one frame ago
RWTexture2D<unorm float4> Col : register(u0); RWTexture2D<float> Dep : register(u1); RWTexture2D<float2> Mv : register(u2);
void Box(float3 ro, float3 rd, float3 c, float3 h, int id, inout float tb, inout float3 nb, inout int ib) { float3 t1 = (c - h - ro) / rd, t2 = (c + h - ro) / rd, a = min(t1, t2), b = max(t1, t2); float tn = max(max(a.x, a.y), a.z), tf = min(min(b.x, b.y), b.z);
    if (tn < tf && tn > 0 && tn < tb) { tb = tn; ib = id; nb = tn == a.x ? float3(-sign(rd.x), 0, 0) : tn == a.y ? float3(0, -sign(rd.y), 0) : float3(0, 0, -sign(rd.z)); } }
float Grid(float2 p, float s) { float2 g = abs(frac(p * s) - 0.5); return min(g.x, g.y) < 0.05 ? 0.45 : 1.0; }
[numthreads(8, 8, 1)] void main(uint3 t : SV_DispatchThreadID) {
    if (any(t.xy >= (uint2)Sz.xy)) return;
    float2 ndc = (t.xy + 0.5 - Sz.zw) / Sz.xy * float2(2, -2) + float2(-1, 1);
    float4 q = mul(float4(ndc, 0.5, 1), InvVP); float3 ro = Eye.xyz, rd = normalize(q.xyz / q.w - ro);
    float tb = 1e30; float3 n = 0; int id = 0;
    { float tp = -ro.y / rd.y; if (rd.y < 0) { tb = tp; n = float3(0, 1, 0); id = 1; } }
    Box(ro, rd, float3(1.6, 0.6, 0.8), float3(0.5, 0.6, 0.5), 2, tb, n, id); Box(ro, rd, float3(-2.2, 1.4, -1.0), float3(0.4, 1.4, 0.4), 3, tb, n, id);
    Box(ro, rd, float3(0.2, 0.9, 3.2), float3(0.05, 1.6, 0.05), 4, tb, n, id); Box(ro, rd, float3(-0.7, 1.9, 2.4), float3(0.9, 0.04, 0.04), 4, tb, n, id);
    Box(ro, rd, float3(Move.x, 0.9, 0.2), float3(0.22, 0.9, 0.18), 5, tb, n, id); Box(ro, rd, float3(Move.x + 0.32, 1.1, 0.2), float3(0.1, 0.35, 0.1), 5, tb, n, id);
    float3 p = ro + rd * tb, c, o = p; if (id == 5) o.x -= Move.x;
    if (id == 1) c = float3(0.45, 0.42, 0.33) * (0.75 + 0.25 * sin(p.x * 9) * sin(p.z * 11)) * Grid(p.xz, 1); else if (id == 2) c = float3(0.8, 0.3, 0.2) * Grid(o.xy + o.zz, 4); else if (id == 3) c = float3(0.3, 0.4, 0.8) * Grid(o.xy + o.zx, 3);
    else if (id == 4) c = float3(0.9, 0.85, 0.25); else c = float3(0.2, 0.7, 0.35) * (0.6 + 0.4 * step(0.5, frac(o.y * 5)));
    c *= 0.4 + 0.6 * saturate(dot(n, normalize(float3(0.4, 0.8, 0.45)))); Col[t.xy] = float4(c, 1);
    float4 a = mul(float4(p, 1), VP); float3 was = p; if (id == 5) was.x += Move.y - Move.x; float4 b = mul(float4(was, 1), Prev);
    Dep[t.xy] = a.z / a.w; Mv[t.xy] = (a.xy / a.w - b.xy / b.w) * float2(0.5, -0.5);
}
)H";
ID3D11Device* d; ID3D11DeviceContext* c; ID3D11ComputeShader* cs; ID3D11Buffer* cbuf;
struct T { ID3D11Texture2D* t = nullptr; ID3D11UnorderedAccessView* u = nullptr; };
static T Make(UINT w, UINT h, DXGI_FORMAT f, DXGI_FORMAT uf) { T r; D3D11_TEXTURE2D_DESC td{ w, h, 1, 1, f, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS }; d->CreateTexture2D(&td, nullptr, &r.t); D3D11_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = uf; u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D; d->CreateUnorderedAccessView(r.t, &u, &r.u); return r; }
// the game's depth: 32 bit + stencil (format 19), which only the depth test can write
struct GameDepth {
    ID3D11Texture2D* t = nullptr; ID3D11DepthStencilView* v = nullptr; ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11DepthStencilState* st = nullptr; UINT w, h;
    GameDepth(UINT w, UINT h) : w(w), h(h) {
        D3D11_TEXTURE2D_DESC td{ w, h, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL }; d->CreateTexture2D(&td, nullptr, &t);
        D3D11_DEPTH_STENCIL_VIEW_DESC vd{ DXGI_FORMAT_D32_FLOAT_S8X24_UINT, D3D11_DSV_DIMENSION_TEXTURE2D }; d->CreateDepthStencilView(t, &vd, &v);
        static const char s[] = "Texture2D<float> D : register(t0); float4 V(uint i : SV_VertexID) : SV_Position { return float4(i == 2 ? 3 : -1, i == 1 ? 3 : -1, 0, 1); } float P(float4 p : SV_Position) : SV_Depth { return D.Load(int3(p.xy, 0)); }";
        ID3DBlob* b = nullptr; D3DCompile(s, sizeof s - 1, "v", 0, 0, "V", "vs_5_0", 0, 0, &b, nullptr); d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs); b->Release();
        D3DCompile(s, sizeof s - 1, "p", 0, 0, "P", "ps_5_0", 0, 0, &b, nullptr); d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ps); b->Release();
        D3D11_DEPTH_STENCIL_DESC q{ TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS }; d->CreateDepthStencilState(&q, &st);
    }
    void From(ID3D11Texture2D* src) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{}; sd.Format = DXGI_FORMAT_R32_FLOAT; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1; ID3D11ShaderResourceView* s = nullptr; d->CreateShaderResourceView(src, &sd, &s);
        D3D11_VIEWPORT vp{ 0, 0, (float)w, (float)h, 0, 1 }; c->ClearState(); c->RSSetViewports(1, &vp); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs, nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->PSSetShaderResources(0, 1, &s); c->OMSetDepthStencilState(st, 0); c->OMSetRenderTargets(0, nullptr, v); c->Draw(3, 0); c->ClearState(); s->Release();
    }
    ~GameDepth() { t->Release(); v->Release(); vs->Release(); ps->Release(); st->Release(); }
};
struct Cam { double V[16], P[16], VP[16], pos[3]; };
// Unity: view looks along -z, x right, y up; lens for a texture: y upside down, depth 1 near .. 0 far
static Cam MakeCam(double x, double y, double z, double pitch, double lens, double aspect) {
    Cam k{}; const double s = sin(pitch), co = cos(pitch); const double R[3] = { 1, 0, 0 }, U[3] = { 0, co, -s }, B[3] = { 0, s, co };
    k.pos[0] = x; k.pos[1] = y; k.pos[2] = z;
    for (int i = 0; i < 3; i++) { k.V[i * 4] = R[i]; k.V[i * 4 + 1] = U[i]; k.V[i * 4 + 2] = B[i]; }
    k.V[12] = -(x * R[0] + y * R[1] + z * R[2]); k.V[13] = -(x * U[0] + y * U[1] + z * U[2]); k.V[14] = -(x * B[0] + y * B[1] + z * B[2]); k.V[15] = 1;
    const double nr = 0.3, fr = 500; k.P[0] = lens; k.P[5] = -lens * aspect; k.P[10] = nr / (fr - nr); k.P[14] = nr * fr / (fr - nr); k.P[11] = -1;
    rb::Mul(k.V, k.P, k.VP); return k;
}
static void Draw(const Cam& k, const Cam& prev, double now, double before, double nx, double ny, T& col, T& dep, T& mv, UINT w, UINT h) {
    struct { float a[16], b[16], p[16], e[4], s[4], m[4]; } q{}; double inv[16]; rb::Inv(k.VP, inv);
    for (int i = 0; i < 16; i++) { q.a[i] = (float)inv[i]; q.b[i] = (float)k.VP[i]; q.p[i] = (float)prev.VP[i]; }
    for (int i = 0; i < 3; i++) q.e[i] = (float)k.pos[i]; q.s[0] = (float)w; q.s[1] = (float)h; q.s[2] = (float)nx; q.s[3] = (float)ny; q.m[0] = (float)now; q.m[1] = (float)before;
    c->UpdateSubresource(cbuf, 0, nullptr, &q, 0, 0); ID3D11UnorderedAccessView* u[3] = { col.u, dep.u, mv.u }, *z[3]{};
    c->CSSetShader(cs, nullptr, 0); c->CSSetConstantBuffers(0, 1, &cbuf); c->CSSetUnorderedAccessViews(0, 3, u, nullptr); c->Dispatch((w + 7) / 8, (h + 7) / 8, 1); c->CSSetUnorderedAccessViews(0, 3, z, nullptr);
}
struct Fake : rb::NgxParams {
    std::map<std::string, float> f; std::map<std::string, unsigned> u; std::map<std::string, ID3D11Resource*> r;
    void Set(const char*, unsigned long long) override {} void Set(const char* n, float v) override { f[n] = v; } void Set(const char*, double) override {} void Set(const char* n, unsigned v) override { u[n] = v; } void Set(const char*, int) override {}
    void Set(const char* n, ID3D11Resource* v) override { r[n] = v; } void Set(const char*, ID3D12Resource*) override {} void Set(const char*, void*) override {}
    int Get(const char*, unsigned long long*) const override { return 0; } int Get(const char* n, float* o) const override { auto i = f.find(n); if (i != f.end()) *o = i->second; return 1; } int Get(const char*, double*) const override { return 0; }
    int Get(const char* n, unsigned* o) const override { auto i = u.find(n); if (i != u.end()) *o = i->second; return 1; } int Get(const char*, int*) const override { return 0; } int Get(const char* n, ID3D11Resource** o) const override { auto i = r.find(n); if (i != r.end()) *o = i->second; return 1; }
    int Get(const char*, ID3D12Resource**) const override { return 0; } int Get(const char*, void**) const override { return 0; } void Reset() override {}
};
static float Half(uint16_t h) { const int e = h >> 10 & 31, m = h & 1023; const float v = e ? ldexpf((float)(m | 1024), e - 25) : ldexpf((float)m, -24); return h >> 15 ? -v : v; }
struct Res { double diff = 0, bad = 0, flat = 0, mv = 0, figure = 0; int n = 0; };
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0); rlog::g_file = stdout;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c))) return puts("no graphics card"), 1;
    ID3DBlob *b = nullptr, *e = nullptr; if (FAILED(D3DCompile(kScene, sizeof kScene - 1, "s", 0, 0, "main", "cs_5_0", 0, 0, &b, &e))) return printf("%s", (char*)e->GetBufferPointer()), 1;
    d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs); D3D11_BUFFER_DESC bd{ 240, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; d->CreateBuffer(&bd, nullptr, &cbuf);
    rb::Prepare(d, true); if (rb::ready != 2) return puts("FAIL shaders"), 1;
    CreateDirectoryA("build\\rebuild_test", nullptr);
    const UINT W = 1840, H = 1034;
    int fails = 0; auto check = [&](bool ok, const char* w) { printf("%s  %s\n", ok ? "PASS" : "FAIL", w); fails += !ok; };
    auto Run = [&](const char* name, UINT w, UINT h, int role, bool save) {
        T col = Make(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM), dep = Make(w, h, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT), mv = Make(w, h, DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_FLOAT);
        GameDepth gd(w, h);
        T fin[2] = { Make(W, H, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM), Make(W, H, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM) }, tru = Make(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM), d2 = Make(W, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT), m2 = Make(W, H, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT);
        vrc_recon_forget(); Cam last[2]{}; int at[2] = { -9, -9 }; Res r; static uint64_t id = 1; const int N = 24;
        for (int f = 0; f < N; f++) {
            const int eye = role ? role - 1 : f & 1; const double fig = -1.5 + f * 0.055, was = fig - 0.055; Cam k[2]; const double head = 0.02 * sin(f * 0.4);
            for (int i = 0; i < 2; i++) k[i] = MakeCam((i ? 0.018 : -0.018) + f * 0.05 + head, 9.2 + 0.3 * head, 9.4 + f * 0.02, 0.75, 4.5, (double)W / H);
            const bool fresh = f - at[eye] > 3; const double nx = ((f * 5) % 8) / 8.0 - 0.45, ny = ((f * 3) % 9) / 9.0 - 0.45;
            Draw(k[eye], fresh ? k[eye] : last[eye], fig, was, nx, ny, col, dep, mv, w, h);
            rb::Job j; j.id = id++; j.eye = eye; j.age = fresh ? 1 : f - at[eye]; j.fresh = fresh; j.rebuild = true; j.jx = (float)nx; j.jy = (float)ny; j.ju = nx / w; j.jv = ny / h;
            for (int i = 0; i < 16; i++) { j.V[i] = (float)k[eye].V[i]; j.P[i] = (float)k[eye].P[i]; } rb::Mul(j.V, j.P, j.VP); memcpy(j.prevVP, fresh ? j.VP : last[eye].VP, sizeof j.VP);
            j.off[0][0] = -0.018; j.off[1][0] = 0.018; rb::Push(j);
            Fake p; p.f["Jitter.Offset.X"] = (float)-nx; p.f["Jitter.Offset.Y"] = (float)-ny; p.f["MV.Scale.X"] = -(float)w; p.f["MV.Scale.Y"] = -(float)h; p.u["DLSS.Render.Subrect.Dimensions.Width"] = w; p.u["DLSS.Render.Subrect.Dimensions.Height"] = h; gd.From(dep.t); p.r["Depth"] = gd.t; p.r["MotionVectors"] = mv.t;
            ID3D11Resource* seen = nullptr; rb::Evaluate(c, &p, [&] { seen = p.r["MotionVectors"]; return 1; });
            if (p.r["MotionVectors"] != mv.t) { puts("FAIL the game's own motion picture was not put back"); fails++; }
            Draw(k[eye], last[eye], fig, was, 0, 0, fin[eye], d2, m2, W, H);   // stands in for DLSS
            if (!rb::Rebuild(c, j, std::array<ID3D11Texture2D*, 2>{ fin[0].t, fin[1].t }.data(), "")) { printf("FAIL %s frame %d refused: %s\n", name, f, rb::why); fails++; break; }
            if (f >= 6) {
                Cam mvPrev = last[eye]; Draw(k[eye ^ 1], k[eye ^ 1], fig, was, 0, 0, tru, d2, m2, W, H); std::vector<uint8_t> a, t, g; rb::Read(c, fin[eye ^ 1].t, a); rb::Read(c, tru.t, t); rb::Read(c, fin[eye].t, g);
                double s = 0, z = 0, fs = 0; size_t bad = 0, fn = 0; for (size_t i = 0; i < a.size(); i += 4) { int x = 0, y = 0; for (int q = 0; q < 3; q++) { x += abs(a[i + q] - t[i + q]); y += abs(g[i + q] - t[i + q]); } s += x / 3.0; z += y / 3.0; bad += x > 72; if (t[i + 1] > 70 && t[i + 1] > t[i] * 2) { fs += x / 3.0; fn++; } }
                const double n = a.size() / 4.0; r.diff += s / n; r.flat += z / n; r.bad += 100.0 * bad / n; r.figure += fn ? fs / fn : 0; r.n++;
                if (!role) { std::vector<uint8_t> got, want; rb::Read(c, (ID3D11Texture2D*)seen, got); T cc = Make(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM), dd = Make(w, h, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT), mm = Make(w, h, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT);
                    Draw(k[eye], mvPrev, fig, fig - 0.055 * (f - at[eye]), nx, ny, cc, dd, mm, w, h); rb::Read(c, mm.t, want); double worst = 0; size_t off = 0; const uint16_t *x = (uint16_t*)got.data(), *y = (uint16_t*)want.data(); for (size_t i = 0; i < got.size() / 4; i++) { const double ex = (Half(x[i * 2]) - Half(y[i * 2])) * w, ey = (Half(x[i * 2 + 1]) - Half(y[i * 2 + 1])) * h, l = sqrt(ex * ex + ey * ey); if (l > worst) worst = l; off += l > 0.5; }
                    r.mv = max(r.mv, 100.0 * off / (got.size() / 4)); for (T* v : { &cc, &dd, &mm }) { v->t->Release(); v->u->Release(); } }
                if (save && f >= N - 2) { const std::string q = std::string("build\\rebuild_test\\") + name + (f & 1 ? "_1" : "_0"); rb::Bmp(q + "_rebuilt.bmp", a.data(), W, H, 0, nullptr); rb::Bmp(q + "_true.bmp", t.data(), W, H, 0, nullptr); rb::Bmp(q + "_diff.bmp", a.data(), W, H, 1, t.data()); }
            }
            at[eye] = f; last[eye] = k[eye];
        }
        r.diff /= r.n; r.flat /= r.n; r.bad /= r.n; r.figure /= r.n;
        printf("      %-26s difference %.2f, clearly wrong %.2f %%, on the runner %.2f (no rebuild: %.2f) | motion for DLSS wrong on %.3f %% of the picture\n", name, r.diff, r.bad, r.figure, r.flat, r.mv);
        for (T* v : { &col, &dep, &mv, &fin[0], &fin[1], &tru, &d2, &m2 }) { v->t->Release(); v->u->Release(); }
        return r;
    };
    const Res turns = Run("turns_full", W, H, 0, true), twoThirds = Run("turns_dlss_quality", 1228, 690, 0, false), left = Run("left_always", W, H, 1, false);
    rb::objFix = false; const Res noObj = Run("no_object_motion", W, H, 0, true); rb::objFix = true;
    vrc_recon_cmd("recon history 0"); const Res noHist = Run("no_old_pictures", W, H, 0, false); vrc_recon_cmd("recon history 1");
    check(turns.diff < turns.flat * 0.2 && turns.bad < 1.0, "the rebuilt eye looks like the really drawn one (full size)");
    check(twoThirds.diff < twoThirds.flat * 0.3 && twoThirds.bad < 2.0, "the same when the game draws at two thirds");
    check(left.diff < left.flat * 0.3, "one eye always drawn works too (the fallback)");
    check(turns.diff <= noHist.diff, "each eye's own last picture helps");
    check(turns.mv < 0.2 && noObj.mv > turns.mv * 3, "DLSS gets motion that matches a two-frame-old picture; without the fix it does not");
    check(rb::unmatched == 0, "every DLSS call was recognised");
    // a wrong label must be refused, not shown
    { rb::Job j; j.id = 999999; j.rebuild = true; ID3D11Texture2D* n[2]{}; check(!rb::Rebuild(c, j, n, ""), "a picture without its depth is refused"); }
    printf("%s\n", vrc_recon_diag()); printf(fails ? "%d FAILED\n" : "ALL PASS\n", fails); return fails;
}
