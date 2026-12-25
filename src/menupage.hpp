// MENU3D (2026-12-25, JJ: the game does not need to go 2D when a menu opens). A menu page used to be painted into both eye pictures; a page in shifted
// pictures sits at the wrong depth, so the world was drawn flat while one was open. Now the game paints its page as always, in the normal UI step
// (MoonRenderPipelineView.DrawUI, so old-style canvases, masks and the live 3D characters are all there), but for the length of that step the picture
// it paints into is swapped for our own see-through one. The headset shows that at the window; the eye pictures hold only the world, in 3D.
// Four marks travel in the game's own list of commands: page begins / ends, 3D characters begin / end.
// This file is the graphics-thread half (tools/test_menupage.cpp tests it); menupage_live.hpp is the game half. Included before hudsheet.hpp.
namespace pg {
enum Mark { kBegin = 2101, kEnd = 2102, kHeroBegin = 2103, kHeroEnd = 2104 };
using fRT = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
static ID3D11DeviceContext* imm = nullptr; static ID3D11Resource* ui = nullptr;   // ui: the game's picture while its page step runs (compared only)
static ID3D11Texture2D *tex = nullptr, *before = nullptr, *after = nullptr; static ID3D11RenderTargetView* rtv = nullptr; static ID3D11UnorderedAccessView* uav = nullptr;
static ID3D11ShaderResourceView *sBefore = nullptr, *sAfter = nullptr; static ID3D11ComputeShader* cs = nullptr; static UINT w = 0, h = 0;
static bool got = false, hero = false, heroDrew = false; static std::atomic<uint64_t> taken{0}, heroes{0}; static std::atomic<bool> solid{true};
template <class T> static void Drop(T*& p) { if (p) p->Release(); p = nullptr; }
static bool Ensure(ID3D11Resource* r) {
    ID3D11Texture2D* t = nullptr; if (!r || FAILED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) return false;
    D3D11_TEXTURE2D_DESC q; t->GetDesc(&q); t->Release(); if (q.SampleDesc.Count != 1) return false;
    if (rtv && w == q.Width && h == q.Height) return true;
    Drop(uav); Drop(rtv); Drop(sBefore); Drop(sAfter); Drop(tex); Drop(before); Drop(after); w = q.Width; h = q.Height;
    ID3D11Device* d = nullptr; r->GetDevice(&d); if (!imm) { d->GetImmediateContext(&imm); imm->Release(); }
    D3D11_TEXTURE2D_DESC a{}; a.Width = w; a.Height = h; a.MipLevels = a.ArraySize = 1; a.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; a.SampleDesc.Count = 1;
    a.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; d->CreateTexture2D(&a, nullptr, &tex);
    a.BindFlags = D3D11_BIND_SHADER_RESOURCE; d->CreateTexture2D(&a, nullptr, &before); d->CreateTexture2D(&a, nullptr, &after);
    D3D11_RENDER_TARGET_VIEW_DESC v{}; v.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = DXGI_FORMAT_R8G8B8A8_UNORM; u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC s{}; s.Format = DXGI_FORMAT_R8G8B8A8_UNORM; s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; s.Texture2D.MipLevels = 1;
    if (tex) { d->CreateRenderTargetView(tex, &v, &rtv); d->CreateUnorderedAccessView(tex, &u, &uav); }
    if (before) d->CreateShaderResourceView(before, &s, &sBefore); if (after) d->CreateShaderResourceView(after, &s, &sAfter);
    if (!cs) {
        // the 3D characters are painted like scenery and leave no solidity of their own: whatever they changed becomes solid
        static const char* src = "Texture2D<float4> a:register(t0); Texture2D<float4> b:register(t1); RWTexture2D<unorm float4> o:register(u0);"
            "[numthreads(8,8,1)] void main(uint2 p:SV_DispatchThreadID){ float4 x=a[p], y=b[p]; if (y.a<1 && any(x.rgb!=y.rgb)) o[p]=float4(y.rgb,1); }";
        ID3DBlob *b = nullptr, *e = nullptr; if (SUCCEEDED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &b, &e))) d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs);
        Drop(b); Drop(e);
    }
    d->Release();
    rlog::Write("MENU3D own see-through page picture %ux%u: %s, solid characters: %s", w, h, rtv ? "ok" : "FAILED", cs && uav && sBefore && sAfter ? "ok" : "not available");
    return rtv != nullptr;
}
// every time the game picks a picture to paint into
static bool Swap(fRT o, ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* v, ID3D11DepthStencilView* d) {
    if (!ui || c != imm || !v || n == 0 || n > 8) return false;
    ID3D11RenderTargetView* a[8]; bool hit = false;
    for (UINT i = 0; i < n; i++) { a[i] = v[i]; if (!v[i]) continue; ID3D11Resource* r = nullptr; v[i]->GetResource(&r); if (r) r->Release(); if (r == ui) { a[i] = rtv; hit = true; } }
    if (!hit) return false;
    got = true; if (hero) heroDrew = true; o(c, n, a, d); return true;
}
static void MakeSolid(fRT o) {
    if (!cs || !uav || !sBefore || !sAfter) return;
    ID3D11RenderTargetView* r[8] = {}; ID3D11DepthStencilView* d = nullptr; imm->OMGetRenderTargets(8, r, &d);
    ID3D11ComputeShader* kc = nullptr; ID3D11ShaderResourceView* ks[2] = {}; ID3D11UnorderedAccessView* ku = nullptr;
    imm->CSGetShader(&kc, nullptr, nullptr); imm->CSGetShaderResources(0, 2, ks); imm->CSGetUnorderedAccessViews(0, 1, &ku);
    o(imm, 0, nullptr, nullptr); imm->CopyResource(after, tex);
    ID3D11ShaderResourceView* s[2] = { sBefore, sAfter }; const UINT keep = ~0u;
    imm->CSSetShader(cs, nullptr, 0); imm->CSSetShaderResources(0, 2, s); imm->CSSetUnorderedAccessViews(0, 1, &uav, &keep); imm->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    imm->CSSetUnorderedAccessViews(0, 1, &ku, &keep); imm->CSSetShaderResources(0, 2, ks); imm->CSSetShader(kc, nullptr, 0);
    UINT n = 0; for (UINT i = 0; i < 8; i++) if (r[i]) n = i + 1;
    o(imm, n, n ? r : nullptr, d);
    for (auto*& x : r) Drop(x); Drop(d); Drop(kc); Drop(ks[0]); Drop(ks[1]); Drop(ku);
    heroes.fetch_add(1);
}
static void OnMark(fRT o, int m, ID3D11Resource* r) {
    if (m == kBegin) {
        ui = nullptr; hero = false; if (!o || !Ensure(r)) return;
        const float zero[4] = {}; imm->ClearRenderTargetView(rtv, zero); ui = r; got = false;
        ID3D11RenderTargetView* now = nullptr; ID3D11DepthStencilView* d = nullptr; imm->OMGetRenderTargets(1, &now, &d);   // already in use: the game would not pick it again
        if (now) Swap(o, imm, 1, &now, d); Drop(now); Drop(d);
    } else if (m == kEnd) { ui = nullptr; hero = false; }
    else if (!ui) return;
    else if (m == kHeroBegin) { hero = solid.load(); heroDrew = false; if (hero && before) imm->CopyResource(before, tex); }
    else if (m == kHeroEnd) { if (hero && heroDrew) MakeSolid(o); hero = false; }
}
// at the game's Present: this frame's page (nullptr = it was not caught)
static ID3D11Texture2D* Take() { const bool g = got; got = false; ui = nullptr; if (g) taken.fetch_add(1); return g ? tex : nullptr; }
}
