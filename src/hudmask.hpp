// HUDMASK (2026-12-25). CheeseUIAPI.Render: when any visible HUD piece uses a mask (stencil), the game first binds the picture and mask buffer of its
// OWN view (MoonRenderPipeline.gameView, fields m_CameraOutputRT / m_CameraOutputDepthStencilRT), not those of the view being drawn. The desktop game has
// only that one view. Ours has more, so from the moment a masked piece showed up the whole HUD went into the left eye's picture: gone from our HUD layer,
// and on menu pages missing from the right eye (JJ, H9 run: 383 HUD lists recorded, none reached our layer). While the UI of another view of ours is
// drawn, the game's view lends that view's two pictures. Main thread only. Included inside main.cpp's anonymous namespace.
namespace hm {
std::atomic<bool> on{true}; static Il2CppObject *own = nullptr, *now = nullptr;   // the game's view, the view being drawn
static std::atomic<uint64_t> lent{0};
struct Drawing { Drawing(Il2CppObject* g, Il2CppObject* v) { own = g; now = v; } ~Drawing() { own = now = nullptr; } };
static FieldInfo* f[2] = {};
struct Lend {
    Il2CppObject* keep[2] = {}; Il2CppObject* to = nullptr;
    Lend() {
        if (!on.load() || !own || !now || own == now || !f[0] || !f[1]) return;
        Il2CppObject* n[2]; for (int i = 0; i < 2; i++) { keep[i] = GetRefField(own, f[i]); n[i] = GetRefField(now, f[i]); }
        if (!IsUnityObjAlive(n[0]) || !IsUnityObjAlive(n[1])) return;
        to = own; for (int i = 0; i < 2; i++) g_il2cpp.field_set_value(to, f[i], n[i]);
        lent.fetch_add(1);
    }
    ~Lend() { if (to) for (int i = 0; i < 2; i++) g_il2cpp.field_set_value(to, f[i], keep[i]); }
};
using fR = void (*)(void*, void*, void*, int, int, const MethodInfo*); static fR oR;
static void hR(void* self, void* vf, void* ctx, int type, int evt, const MethodInfo* m) { Lend l; oR(self, vf, ctx, type, evt, m); }
static void Install() {
    static bool tried = false; if (tried) return; tried = true;
    f[0] = g_il2cpp.class_get_field_from_name(g_u.cView, "m_CameraOutputRT"); f[1] = g_il2cpp.class_get_field_from_name(g_u.cView, "m_CameraOutputDepthStencilRT");
    const bool h = f[0] && f[1] && wh::Hook("Moon.CheeseUI", "CheeseUIAPI", "Render", 4, (void*)hR, (void**)&oR);
    rlog::Write("HUDMASK masked HUD pieces go to the view being drawn: %s", h ? "ready" : "NOT available");
}
static void Stat() {
    static uint64_t s0 = 0, l0 = 0; const uint64_t s = hs::astray.load(), l = lent.load();
    rlog::Write("HUDMASK %s: HUD drawn for another view %llu times, HUD pictures that left our layer %llu", on.load() ? "on" : "OFF", (unsigned long long)(l - l0), (unsigned long long)(s - s0)); s0 = s; l0 = l;
}
}
