// LOADHOLD, the game half (loadhold.hpp has the story). Main thread, except Keep / kept (the game's render thread). Included inside main.cpp's anonymous namespace.
// Facts (STATIC, PLAN.md LOADHOLD): LoadingScreenAPI.ActiveMode has a value while a loading screen is on; the black fade stays down UNDER it the whole time.
namespace ldl {
static std::atomic<bool> on{true}; static ld::Hold hold; static ld::Show show = ld::kGame;
static int Off(Il2CppClass* c, const char* n) { FieldInfo* f = c ? g_il2cpp.class_get_field_from_name(c, n) : nullptr; return f ? (int)g_il2cpp.field_get_offset(f) : -1; }
template <class T> static T At(Il2CppObject* o, int off) { return *reinterpret_cast<T*>((uint8_t*)o + off); }
static Il2CppObject* Static(Il2CppClass* c, int off) { uint8_t* s = c ? *reinterpret_cast<uint8_t**>((uint8_t*)c + 0xb8) : nullptr; return s ? *reinterpret_cast<Il2CppObject**>(s + off) : nullptr; }   // 0xb8 = static_fields, null until the game uses the class
static ld::In Read() {
    static Il2CppClass *cVf, *cBind, *cCore; static int o[19]; static bool tried = false, ok = false;
    if (!tried) {
        tried = true; auto C = [](const char* ns, const char* n) { return g_il2cpp.FindClassAnywhere(ns, n); };
        cVf = C("Moon.TheLoop", "ViewFrame"); cBind = C("frameworks.session", "SessionViewBinding"); cCore = C("Moon.Forsaken", "Core");
        Il2CppClass *l = C("Moon.LoadingScreen", "LoadingScreenAPI"), *f = C("Moon.GameSession", "ClientFlowAPI"), *s = C("Moon.Streaming", "StreamingAPI"),
                    *g = C("Moon.Streaming", "GameStreamingState"), *w = C("Moon.Streaming", "WorldStreamingState"), *d = C("Moon.Forsaken", "ScreenFader");
        const int v[19] = { Off(cVf, "s_activeViewFrame"), Off(cVf, "LoadingScreen"), Off(cVf, "ClientFlow"), Off(cVf, "Streaming"), Off(l, "ActiveMode"), Off(l, "FadeActive"), Off(l, "CurrentLoadingScreenData"),
            Off(f, "Stage"), Off(cBind, "s_instance"), Off(cBind, "m_state"), Off(cBind, "m_teleportationHandler"), Off(cCore, "Instance"), Off(cCore, "ScreenFader"), Off(d, "m_curtainState"),
            Off(s, "ActiveStreamingState"), Off(g, "WorldStreaming"), Off(w, "LoadingPayloads"), Off(w, "HighPriorityLoadQueue"), Off(C("Moon.LoadingScreen", "LoadingScreenData"), "ShowScreen") };
        ok = true; for (int i = 0; i < 19; i++) { o[i] = v[i]; if (v[i] < 0) { ok = false; rlog::Write("LOADHOLD game field %d not found", i); } }
        rlog::Write("LOADHOLD the game's loading state: %s", ok ? "found" : "NOT found, loading shows as before");
    }
    ld::In r; LARGE_INTEGER q, f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f); r.ms = q.QuadPart * 1000.0 / f.QuadPart;
    if (!ok) return r;
    Il2CppObject* vf = Static(cVf, o[0]); if (!vf) return r;
    Il2CppObject *l = At<Il2CppObject*>(vf, o[1]), *flow = At<Il2CppObject*>(vf, o[2]); if (!l || !flow) return r;
    r.known = true; r.up = At<uint8_t>(l, o[4]) != 0;
    if (Il2CppObject* d = At<Il2CppObject*>(l, o[6])) if (!At<uint8_t>(d, o[18])) r.up = false;   // a short move inside the world: only black, no loading screen
    const int stage = At<int>(flow, o[7]);   // 0 start-up, 1 to the main menu, 2 main menu, 3 to the game, 4 in the game, 5 quitting, 6 to the next session
    r.world = stage == 3 || stage == 4 || stage == 6;
    Il2CppObject* b = Static(cBind, o[8]);
    r.arrived = stage == 4 && b && At<int>(b, o[9]) == 11 && !At<Il2CppObject*>(b, o[10]) && !At<uint8_t>(l, o[5]) && !At<Il2CppObject*>(l, o[6]);
    Il2CppObject* core = Static(cCore, o[11]); Il2CppObject* fade = IsUnityObjAlive(core) ? At<Il2CppObject*>(core, o[12]) : nullptr;
    r.open = !IsUnityObjAlive(fade) || At<int>(fade, o[13]) == 3;   // 3 = fully raised
    if (Il2CppObject* s = At<Il2CppObject*>(vf, o[3])) if (Il2CppObject* g = At<Il2CppObject*>(s, o[14])) if (Il2CppObject* w = At<Il2CppObject*>(g, o[15]))
        for (int k = 16; k < 18; k++) if (Il2CppObject* list = At<Il2CppObject*>(w, o[k])) if (At<int>(list, 0x18) > 0) r.streaming = true;   // List.Count
    return r;
}
// once per frame, before anything is decided about the picture
static ld::Show Step() {
    const ld::In i = Read(); const ld::Show was = show; show = hold.Step(i, on.load());
    static double since = 0, hid = 0; static int last = -1; static int logs = 0;
    const int sig = show | (i.up << 2) | (i.world << 3) | (i.arrived << 4) | (i.open << 5) | ((show == ld::kHold && i.streaming) << 6);
    if (sig != last && (show || was || last < 0) && logs++ < 400) rlog::Write("LOADHOLD %s | loading screen %d, world %d, arrived %d, fade gone %d, still arriving %d", show == ld::kLoading ? "loading screen" : show == ld::kHold ? "HOLDING its last picture" : "the game", i.up, i.world, i.arrived, i.open, i.streaming);
    last = sig;
    if (show != was) {
        if (show == ld::kHold) hid = i.ms;
        if (show == ld::kLoading && was == ld::kGame) since = i.ms;
        if (show == ld::kGame) rlog::Write("LOADHOLD done after %.1f s, %.1f s of it held: %s", (i.ms - since) / 1000, was == ld::kHold ? (i.ms - hid) / 1000 : 0.0, was == ld::kHold ? hold.why : "loading screen closed");
    }
    return show;
}
// render thread: keep the loading picture; give it back while holding (nullptr = none kept)
static ID3D11Texture2D* kept = nullptr;
static void Keep(ID3D11Texture2D* t) {
    D3D11_TEXTURE2D_DESC a{}, b{}; t->GetDesc(&a); if (kept) kept->GetDesc(&b);
    ID3D11Device *d = nullptr, *kd = nullptr; t->GetDevice(&d); if (kept) kept->GetDevice(&kd);
    if (!kept || kd != d || a.Width != b.Width || a.Height != b.Height || a.Format != b.Format) {
        if (kept) { kept->Release(); kept = nullptr; }
        a.MipLevels = a.ArraySize = 1; a.Usage = D3D11_USAGE_DEFAULT; a.BindFlags = D3D11_BIND_SHADER_RESOURCE; a.CPUAccessFlags = a.MiscFlags = 0;
        const HRESULT h = d->CreateTexture2D(&a, nullptr, &kept); rlog::Write("LOADHOLD picture %ux%u: %s", a.Width, a.Height, SUCCEEDED(h) ? "ok" : "FAILED");
    }
    ID3D11DeviceContext* c = nullptr; d->GetImmediateContext(&c); if (kept) c->CopySubresourceRegion(kept, 0, 0, 0, 0, t, 0, nullptr); c->Release();
    if (kd) kd->Release(); d->Release();
}
}
