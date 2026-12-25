// MENU3D, the game half (menupage.hpp has the story). Main thread. Included inside main.cpp's anonymous namespace after worldhud.hpp.
namespace pgl {
static Il2CppObject* view = nullptr;                    // the view whose page step is to be caught, only while that eye is drawn
static bool ready = false, broken = false; static uint64_t asked = 0, base = 0; static FieldInfo *fOut = nullptr, *fCtx = nullptr, *fCmd = nullptr;
struct For { explicit For(Il2CppObject* v) { view = v; } ~For() { view = nullptr; } };
static void __stdcall Run(int id, void* data) { pg::OnMark(hs::oRT, id, (ID3D11Resource*)data); }   // graphics thread
static bool Put(Il2CppObject* v, int id, void* data) {
    Il2CppObject* ctx = GetRefField(v, fCtx); Il2CppObject* cmd = ctx ? GetRefField(ctx, fCmd) : nullptr; if (!cmd) return false;
    void* cb = (void*)&Run; void* a[3] = { &cb, &id, &data }; return InvokeVoid(g_u.mCmdIssuePlugin, cmd, a);
}
using fUI = bool (*)(Il2CppObject*, const MethodInfo*); static fUI oUI; using fHero = void (*)(Il2CppObject*, const MethodInfo*); static fHero oHero;
static bool hUI(Il2CppObject* v, const MethodInfo* m) {
    if (!view || v != view) return oUI(v, m);
    asked++;
    Il2CppObject* out = GetRefField(v, fOut); void* p = IsUnityObjAlive(out) ? GetNativeTexPtr(out) : nullptr;
    const bool on = p && Put(v, pg::kBegin, p); const bool r = oUI(v, m); if (on) Put(v, pg::kEnd, nullptr); return r;
}
static void hHero(Il2CppObject* v, const MethodInfo* m) {
    const bool on = view && v == view && Put(v, pg::kHeroBegin, nullptr); oHero(v, m); if (on) Put(v, pg::kHeroEnd, nullptr);
}
static void Install() {
    static bool tried = false; if (tried) return; tried = true;
    fOut = g_il2cpp.class_get_field_from_name(g_u.cView, "m_CameraOutputRT"); fCtx = g_il2cpp.class_get_field_from_name(g_u.cView, "m_context");
    Il2CppClass* c = g_il2cpp.FindClassAnywhere(nullptr, "MoonRenderContext"); fCmd = c ? g_il2cpp.class_get_field_from_name(c, "m_currentCommandBuffer") : nullptr;
    auto hook = [](const char* n, void* h, void** o) { const MethodInfo* m = FindMethod(g_u.cView, n, 0); MH_STATUS s = m ? MH_CreateHook((void*)m->methodPointer, h, o) : MH_ERROR_FUNCTION_NOT_FOUND; if (s == MH_OK) s = MH_EnableHook((void*)m->methodPointer); return s == MH_OK; };
    const bool f = fOut && fCtx && fCmd && g_u.mCmdIssuePlugin; const bool a = f && hook("DrawUI", (void*)&hUI, (void**)&oUI), b = a && hook("DrawCharPreview", (void*)&hHero, (void**)&oHero);
    ready = a; rlog::Write("MENU3D the game's page step: %s, its 3D characters: %s", a ? "found" : "NOT found, menus stay flat", b ? "found" : "NOT found");
}
// may this frame's page go on its own layer? If the page does not arrive there it is put back into the picture (flat), so a menu is never missing.
static bool Can() {
    Install(); if (!ready || !hs::oRT) return false;
    static uint64_t mark = 0; if (const uint64_t t = pg::taken.load(); t > mark + 100) { mark = t; base = asked > t ? asked - t : 0; }   // pages keep arriving: single lost ones must not add up
    if (!broken && asked - base > pg::taken.load() + 40) { broken = true; rlog::Write("MENU3D the page did not reach its own layer (%llu asked, %llu arrived): menus are flat again", (unsigned long long)asked, (unsigned long long)pg::taken.load()); }
    return !broken;
}
static void Reset() { broken = false; const uint64_t t = pg::taken.load(); base = asked > t ? asked - t : 0; }
static void Stat() { static uint64_t a0 = 0, t0 = 0, h0 = 0; const uint64_t t = pg::taken.load(), h = pg::heroes.load();
    if (asked != a0) rlog::Write("MENU3D %s: pages asked %llu, arrived %llu, 3D characters made solid %llu", broken ? "GAVE UP" : "on", (unsigned long long)(asked - a0), (unsigned long long)(t - t0), (unsigned long long)(h - h0)); a0 = asked; t0 = t; h0 = h; }
}
