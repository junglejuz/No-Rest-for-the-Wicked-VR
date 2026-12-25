// `gputrace`: one frame of the game's D3D11 work (targets, clears, draws with blend state) -> NrtwVR\gputrace.txt. Hooks go in on the
// first request only. Included inside main.cpp's anonymous namespace.
namespace gt {
FILE* f = nullptr; std::atomic<int> state{0};   // 1 asked, 2 recording
using fRT = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
using fClr = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);
using fDI = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using fD = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using fDII = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using fDin = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using fDisp = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT);
using fCopy = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
fRT oRT; fClr oClr; fDI oDI; fD oD; fDII oDII; fDin oDin; fDisp oDisp; fCopy oCopy;
static void Tex(ID3D11View* v, char* b, size_t n) {
    if (!v) { snprintf(b, n, "-"); return; }
    ID3D11Resource* r = nullptr; v->GetResource(&r); ID3D11Texture2D* t = nullptr; snprintf(b, n, "%p", (void*)r);
    if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); snprintf(b, n, "%p %ux%u f%d", (void*)r, d.Width, d.Height, (int)d.Format); t->Release(); }
    if (r) r->Release();
}
static bool On() { return state.load() == 2 && f; }
static void Draw(ID3D11DeviceContext* c, const char* k, UINT n, UINT inst) {
    ID3D11BlendState* bs = nullptr; float bf[4]; UINT m; c->OMGetBlendState(&bs, bf, &m); char b[96] = "opaque";
    if (bs) { D3D11_BLEND_DESC d; bs->GetDesc(&d); auto& r = d.RenderTarget[0]; if (r.BlendEnable) snprintf(b, sizeof b, "blend c %d/%d op%d a %d/%d op%d wm%x", r.SrcBlend, r.DestBlend, r.BlendOp, r.SrcBlendAlpha, r.DestBlendAlpha, r.BlendOpAlpha, r.RenderTargetWriteMask); else snprintf(b, sizeof b, "opaque wm%x", r.RenderTargetWriteMask); bs->Release(); }
    ID3D11ShaderResourceView* s[3] = {}; c->PSGetShaderResources(0, 3, s); char t[3][80]; for (int i = 0; i < 3; i++) { Tex(s[i], t[i], 80); if (s[i]) s[i]->Release(); }
    ID3D11PixelShader* ps = nullptr; c->PSGetShader(&ps, nullptr, nullptr); if (ps) ps->Release();
    fprintf(f, "   %s %u x%u %s ps=%p t0=[%s] t1=[%s] t2=[%s]\n", k, n, inst, b, (void*)ps, t[0], t[1], t[2]);
}
static void STDMETHODCALLTYPE hRT(ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* v, ID3D11DepthStencilView* d) {
    oRT(c, n, v, d); if (!On()) return; fprintf(f, "RT %u:", n); char b[80]; for (UINT i = 0; i < n && v; i++) { Tex(v[i], b, 80); fprintf(f, " [%s]", b); } Tex(d, b, 80); fprintf(f, " depth [%s]\n", b);
}
static void STDMETHODCALLTYPE hClr(ID3D11DeviceContext* c, ID3D11RenderTargetView* v, const FLOAT k[4]) { oClr(c, v, k); if (On()) { char b[80]; Tex(v, b, 80); fprintf(f, "CLEAR [%s] %.3f %.3f %.3f %.3f\n", b, k[0], k[1], k[2], k[3]); } }
static void STDMETHODCALLTYPE hDI(ID3D11DeviceContext* c, UINT n, UINT s, INT b) { oDI(c, n, s, b); if (On()) Draw(c, "DrawIndexed", n, 1); }
static void STDMETHODCALLTYPE hD(ID3D11DeviceContext* c, UINT n, UINT s) { oD(c, n, s); if (On()) Draw(c, "Draw", n, 1); }
static void STDMETHODCALLTYPE hDII(ID3D11DeviceContext* c, UINT n, UINT i, UINT s, INT b, UINT q) { oDII(c, n, i, s, b, q); if (On()) Draw(c, "DrawIndexedInst", n, i); }
static void STDMETHODCALLTYPE hDin(ID3D11DeviceContext* c, UINT n, UINT i, UINT s, UINT q) { oDin(c, n, i, s, q); if (On()) Draw(c, "DrawInst", n, i); }
static void STDMETHODCALLTYPE hDisp(ID3D11DeviceContext* c, UINT x, UINT y, UINT z) { oDisp(c, x, y, z); if (On()) { ID3D11UnorderedAccessView* u = nullptr; c->CSGetUnorderedAccessViews(0, 1, &u); char b[80]; Tex(u, b, 80); if (u) u->Release(); fprintf(f, "Dispatch %u %u %u u0=[%s]\n", x, y, z, b); } }
static void STDMETHODCALLTYPE hCopy(ID3D11DeviceContext* c, ID3D11Resource* d, ID3D11Resource* s) { oCopy(c, d, s); if (On()) fprintf(f, "COPY %p <- %p\n", (void*)d, (void*)s); }
static void OnPresent(ID3D11Device* dev) {
    int s = state.load(); if (s == 0) return;
    if (s == 2) { if (f) fclose(f); f = nullptr; state = 0; rlog::Write("GPUTRACE done"); return; }
    static bool hooked = false;
    if (!hooked) { hooked = true; ID3D11DeviceContext* c = nullptr; dev->GetImmediateContext(&c); void** vt = *reinterpret_cast<void***>(c); int ok = 0;
        struct { int i; void* h; void** o; } h[] = { {33, (void*)hRT, (void**)&oRT}, {50, (void*)hClr, (void**)&oClr}, {12, (void*)hDI, (void**)&oDI}, {13, (void*)hD, (void**)&oD}, {20, (void*)hDII, (void**)&oDII}, {21, (void*)hDin, (void**)&oDin}, {41, (void*)hDisp, (void**)&oDisp}, {47, (void*)hCopy, (void**)&oCopy} };
        for (auto& e : h) if (MH_CreateHook(vt[e.i], e.h, e.o) == MH_OK && MH_EnableHook(vt[e.i]) == MH_OK) ok++;
        c->Release(); rlog::Write("GPUTRACE hooks %d/8", ok); }
    fopen_s(&f, (g_modDir + "\\gputrace.txt").c_str(), "w"); state = 2;
}
}
