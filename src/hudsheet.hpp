// HUDSHEET redirect (2026-12-23). The game draws its UI with premultiplied coverage alpha (ONE / INV_SRC_ALPHA) into a pooled
// R11G11B10 picture: the alpha is thrown away and every sheet came out solid. While the HUD view renders, that one target is swapped
// for our own sRGB picture with alpha, so colour and transparency arrive exactly as the game blends them.
// Order seen in one HUD view: [our HUD texture bound + cleared] -> [UI picture bound, cleared, UI drawn] -> [our HUD texture: final blit].
// Runs on Unity's render thread. Included inside main.cpp's anonymous namespace.
namespace hs {
std::atomic<ID3D11Resource*> sheet{nullptr};   // native texture of g_hudRT, published by the main thread (compared only, never used)
// sheet 0 = the fixed HUD, 1 and 2 = pieces that belong to something in the world, 3 = the stamina wheel (worldhud.hpp)
constexpr int kSheets = 4, kTag = 8192;
ID3D11Texture2D* tex[kSheets] = {}; ID3D11RenderTargetView* rtv[kSheets] = {}; UINT w = 0, h = 0;
int lay = 0; bool used[kSheets] = {}; std::atomic<uint64_t> drawn[kSheets];
int phase = 0; ID3D11Resource* ui = nullptr; std::atomic<uint64_t> frames{0}, astray{0}; bool strayed = false; bool gotFrame = false; ID3D11DeviceContext* imm = nullptr;
using fRT = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
fRT oRT = nullptr;
static bool Ensure(ID3D11DeviceContext* c, UINT W, UINT H) {
    if (rtv[0] && w == W && h == H) return true;
    for (int i = 0; i < kSheets; i++) { if (rtv[i]) { rtv[i]->Release(); rtv[i] = nullptr; } if (tex[i]) { tex[i]->Release(); tex[i] = nullptr; } }
    ID3D11Device* d = nullptr; c->GetDevice(&d); if (!d) return false;
    D3D11_TEXTURE2D_DESC t{}; t.Width = W; t.Height = H; t.MipLevels = t.ArraySize = 1; t.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; t.SampleDesc.Count = 1;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_RENDER_TARGET_VIEW_DESC v{}; v.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    bool all = true;
    for (int i = 0; i < kSheets; i++) { if (SUCCEEDED(d->CreateTexture2D(&t, nullptr, &tex[i]))) d->CreateRenderTargetView(tex[i], &v, &rtv[i]); all = all && rtv[i]; }
    if (!all) for (int i = 0; i < kSheets; i++) { if (rtv[i]) { rtv[i]->Release(); rtv[i] = nullptr; } if (tex[i]) { tex[i]->Release(); tex[i] = nullptr; } }
    d->Release(); w = W; h = H;
    rlog::Write("HUDSHEET own picture with transparency %ux%u: %s", W, H, all ? "ok" : "FAILED");
    return all;
}
static void STDMETHODCALLTYPE hRT(ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* v, ID3D11DepthStencilView* d) {
    if (pg::ui && pg::Swap(oRT, c, n, v, d)) return;   // a menu page on its way to its own layer
    ID3D11Resource* want = sheet.load(std::memory_order_relaxed);
    if (want && n == 1 && v && v[0] && c == imm) {
        ID3D11Resource* r = nullptr; v[0]->GetResource(&r); if (r) r->Release();   // compared only
        if (r == want) { if (phase == 0) phase = 1; else if (phase == 2) phase = 3; }
        else if (phase == 1) {
            ID3D11Texture2D* t = nullptr;
            if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) {
                D3D11_TEXTURE2D_DESC q; t->GetDesc(&q); t->Release();
                if (q.Format == DXGI_FORMAT_R11G11B10_FLOAT && q.SampleDesc.Count == 1 && Ensure(c, q.Width, q.Height)) {
                    const float zero[4] = {}; for (int i = 0; i < kSheets; i++) { c->ClearRenderTargetView(rtv[i], zero); used[i] = false; }
                    ui = r; phase = 2; gotFrame = true; lay = 0; strayed = false;
                }
            }
        }
        if (phase == 2 && r && r != ui && r != want && !strayed) {   // another picture just like the UI's: the HUD is leaving our layer (hudmask.hpp)
            ID3D11Texture2D* t = nullptr; if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { D3D11_TEXTURE2D_DESC q; t->GetDesc(&q); t->Release(); if (q.Format == DXGI_FORMAT_R11G11B10_FLOAT && d) { strayed = true; astray.fetch_add(1); } }
        }
        if (phase == 2 && r == ui) { oRT(c, n, &rtv[lay], d); return; }
    }
    oRT(c, n, v, d);
}
// The game's own UI (CheeseUI) is laid out for the desktop and drawn with a desktop-sized viewport (3840x2160 here): on our smaller
// pictures (HUD layer 1920x1080, eye 1280x720) that showed only the bottom-left part, two or three times too big. Whenever a viewport
// is larger than the picture it draws into, it is fitted to that picture, scissor included.
using fVP = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*); using fSR = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_RECT*);
fVP oVP = nullptr; fSR oSR = nullptr; float vpS = 1.0f; std::atomic<bool> fit{true}; std::atomic<int> screenW{0}, screenH{0};
// a piece starts drawing (its viewport is the first thing in its list): send it to its own sheet
static void Pick(ID3D11DeviceContext* c, int want) {
    if (phase != 2 || want == lay) return;
    ID3D11RenderTargetView* now = nullptr; ID3D11DepthStencilView* d = nullptr; c->OMGetRenderTargets(1, &now, &d);
    if (now && now == rtv[lay]) { oRT(c, 1, &rtv[want], d); lay = want; if (!used[want]) { used[want] = true; drawn[want].fetch_add(1); } }
    if (now) now->Release(); if (d) d->Release();
}
static void STDMETHODCALLTYPE hVP(ID3D11DeviceContext* c, UINT n, const D3D11_VIEWPORT* v) {
    D3D11_VIEWPORT plain; int want = 0;
    if (n == 1 && v && v->Width > (float)kTag) {   // tagged by worldhud.hpp: the sheet number is in the width
        // the rest must be screen-shaped; a shadow atlas (8192 or 16384 square) is not
        const int k = (int)v->Width / kTag, rest = (int)v->Width - k * kTag;
        if (k < kSheets && v->Height >= 64 && rest > v->Height && rest < v->Height * 5) { plain = *v; plain.Width = (float)rest; v = &plain; want = k; }
    }
    if (c == imm) Pick(c, want);
    if (gt::On() && n && v) fprintf(gt::f, "VP %.0f,%.0f %.0fx%.0f\n", v->TopLeftX, v->TopLeftY, v->Width, v->Height);
    if (c == imm) {
        vpS = 1.0f;
        if (n == 1 && v && fit.load() && (int)v->Width == screenW.load() && (int)v->Height == screenH.load() && v->TopLeftX == 0 && v->TopLeftY == 0) {
            ID3D11RenderTargetView* rt = nullptr; c->OMGetRenderTargets(1, &rt, nullptr);
            ID3D11Resource* r = nullptr; ID3D11Texture2D* t = nullptr; D3D11_TEXTURE2D_DESC q{};
            if (rt) { rt->GetResource(&r); rt->Release(); }
            if (r) { if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { t->GetDesc(&q); t->Release(); } r->Release(); }
            if (q.Width > 64 && q.Width < (UINT)v->Width && q.Height < (UINT)v->Height) {
                static UINT seen[8]; static int k = 0; bool old = false; for (int i = 0; i < k; i++) old |= seen[i] == q.Width;
                if (!old && k < 8) { seen[k++] = q.Width; rlog::Write("HUDSHEET game UI drawn for %.0fx%.0f fitted to a %ux%u picture", v->Width, v->Height, q.Width, q.Height); }
                vpS = q.Width / v->Width; D3D11_VIEWPORT f = *v; f.Width = (float)q.Width; f.Height = (float)q.Height; oVP(c, 1, &f); return;
            }
        }
    }
    oVP(c, n, v);
}
static void STDMETHODCALLTYPE hSR(ID3D11DeviceContext* c, UINT n, const D3D11_RECT* r) {
    if (gt::On() && n && r) fprintf(gt::f, "SC %ld,%ld %ldx%ld\n", r->left, r->top, r->right - r->left, r->bottom - r->top);
    if (c == imm && n == 1 && r && vpS != 1.0f) {
        D3D11_RECT q{ (LONG)floorf(r->left * vpS), (LONG)floorf(r->top * vpS), (LONG)ceilf(r->right * vpS), (LONG)ceilf(r->bottom * vpS) }; oSR(c, 1, &q); return;
    }
    oSR(c, n, r);
}
// at the game's Present: the finished HUD picture of this frame (nullptr = the UI was not drawn)
static void Install(ID3D11Device* dev) {
    if (!oRT) {
        dev->GetImmediateContext(&imm); void** vt = *reinterpret_cast<void***>(imm); imm->Release();
        MH_STATUS s = MH_CreateHook(vt[33], (void*)hRT, (void**)&oRT); if (s == MH_OK) s = MH_EnableHook(vt[33]);
        MH_STATUS a = MH_CreateHook(vt[44], (void*)hVP, (void**)&oVP); if (a == MH_OK) a = MH_EnableHook(vt[44]);
        MH_STATUS b = MH_CreateHook(vt[45], (void*)hSR, (void**)&oSR); if (b == MH_OK) b = MH_EnableHook(vt[45]);
        rlog::Write("HUDSHEET redirect hook %d, viewport %d, scissor %d", (int)s, (int)a, (int)b);
        if (!oRT) oRT = reinterpret_cast<fRT>(vt[33]);
    }
}
static ID3D11Texture2D* Take() {
    const bool got = gotFrame; phase = 0; ui = nullptr; gotFrame = false; vpS = 1.0f;
    if (got && frames.fetch_add(1) == 0) rlog::Write("HUDSHEET first HUD picture with transparency");
    return got ? tex[0] : nullptr;
}
// after Take(): a world sheet of the same frame, nullptr = nothing was drawn into it
static ID3D11Texture2D* TakeWorld(int i) { return used[i] ? tex[i] : nullptr; }
}
