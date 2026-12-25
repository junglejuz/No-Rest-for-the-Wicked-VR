// GAMEFX, the part that needs the running game (gamefx.hpp has the rules; tools/test_gamefx.cpp tests those)
namespace fx {
enum { kDlss, kFsr3, kBlur, kDof, kRefl, kFog, kBounce, kBounce2, kBounce3, kCount };
static Field f[kCount] = { {"DLSSMode", 4}, {"FSR3Mode", 4}, {"MotionBlurEnabled", 1}, {"DOFEnabled", 1}, {"SSREnabled", 1}, {"VolumetricPassEnabled", 1},
                           {"LightBounceMainEnabled", 1}, {"LightBounceOtherEnabled", 1}, {"LightBounceEmissiveEnabled", 1} };
static Field dlssOn{"DLSSEnabled", 1}, resScale{"ResolutionScale", 4}, hdr{"HDREnabled", 1};
static uint8_t* asset = nullptr; static FieldInfo *fW = nullptr, *fH = nullptr; static int drawW = 0, drawH = 0;
std::atomic<float> shake{1.0f}, camDist{1.0f}; static uint64_t shakes = 0, zooms = 0; static float lastZoom = 0;

static void Find(Field& x, Il2CppClass* c) { FieldInfo* i = g_il2cpp.class_get_field_from_name(c, x.name); x.off = i ? (int)g_il2cpp.field_get_offset(i) : -1; x.held = false; }
static void Log(const char* why) {
    if (!asset) { rlog::Write("GAMEFX %s: game settings not reached yet", why); return; }
    std::string s; char t[96];
    for (Field& x : f) { if (x.off < 0) { s += std::string(" ") + x.name + "=MISSING"; continue; } const uint32_t cur = Read(asset + x.off, x.size); snprintf(t, sizeof t, x.held ? " %s=%u(game %u)" : " %s=%u", x.name, cur, x.base); s += t; }
    float rs = 0; if (resScale.off >= 0) memcpy(&rs, asset + resScale.off, 4);
    rlog::Write("GAMEFX %s:%s | DLSS %d, scale %.3f, HDR %d | eye %dx%d drawn at %dx%d | shake x%.2f (%llu calls), camera distance x%.2f (last %.2f m, %llu calls)", why, s.c_str(),
                dlssOn.off >= 0 ? asset[dlssOn.off] : -1, rs, hdr.off >= 0 ? asset[hdr.off] : -1, g_eyeRTW, g_eyeRTH, drawW, drawH, shake.load(), (unsigned long long)shakes,
                camDist.load(), lastZoom, (unsigned long long)zooms);
}
// before each pair, game's main thread. on = VR is drawing; false = everything back to the game's own values.
static void Apply(Il2CppObject* view, const VrConfig& c, bool on) {
    Il2CppObject* o = GetRefField(view, g_u.fViewOwner);
    if (!o) return;
    if ((uint8_t*)o != asset) { asset = (uint8_t*)o; for (Field& x : f) Find(x, o->klass); Find(dlssOn, o->klass); Find(resScale, o->klass); Find(hdr, o->klass); Log("found"); }
    static const uint32_t mode[5] = { 0, 4, 0, 1, 2 };   // panel order: as the game, full size, quality, balanced, performance
    const int u = c.upscale < 0 || c.upscale > 4 ? 0 : c.upscale;
    Hold(f[kDlss], asset, on && u, mode[u]); Hold(f[kFsr3], asset, on && u, mode[u]);
    Hold(f[kBlur], asset, on && !c.motionBlur, 0); Hold(f[kDof], asset, on && !c.depthBlur, 0); Hold(f[kRefl], asset, on && !c.reflections, 0); Hold(f[kFog], asset, on && !c.fogLight, 0);
    for (int i = kBounce; i <= kBounce3; i++) Hold(f[i], asset, on && !c.bounceLight, 0);
    shake.store(on ? c.cameraShake : 1.0f); camDist.store(on ? c.cameraDist : 1.0f);
    static VrConfig was; static int logs = 0;
    if ((was.upscale != c.upscale || was.motionBlur != c.motionBlur || was.depthBlur != c.depthBlur || was.reflections != c.reflections || was.fogLight != c.fogLight || was.bounceLight != c.bounceLight) && logs++ < 60) Log("changed");
    was = c;
}
// what the game really drew this eye at, before its upscaler
static void AfterEye(Il2CppObject* view) {
    if (!fW) { fW = g_il2cpp.class_get_field_from_name(view->klass, "m_WidthDRS"); fH = g_il2cpp.class_get_field_from_name(view->klass, "m_HeightDRS"); }
    if (fW && fH) { drawW = GetValField<int>(view, fW); drawH = GetValField<int>(view, fH); }
}
using fShake = void (*)(void*, Vec3*, Vec3*, const MethodInfo*); fShake oShake;
static void hShake(void* self, Vec3* off, Vec3* rot, const MethodInfo* m) {
    const float k = shake.load(); Vec3 a = *off, b = *rot; if (a.x || a.y || a.z || b.x || b.y || b.z) shakes++;
    a.x *= k; a.y *= k; a.z *= k; b.x *= k; b.y *= k; b.z *= k; oShake(self, &a, &b, m);
}
using fZoom = float (*)(void*, const MethodInfo*); fZoom oZoom[3];
template <int I> static float hZoom(void* self, const MethodInfo* m) { const float z = oZoom[I](self, m) * camDist.load(); if (I == 0) { zooms++; lastZoom = z; } return z; }
static void Install() {
    const bool a = sm::HookM("Moon.Forsaken", "PlayerCamera", "ApplyCameraShake", 2, (void*)&hShake, (void**)&oShake);
    const bool r = sm::HookM("Moon.Forsaken", "PlayerCamera", "get_RelaxedZoom", 0, (void*)&hZoom<0>, (void**)&oZoom[0]);
    const bool n = sm::HookM("Moon.Forsaken", "PlayerCamera", "get_MinZoom", 0, (void*)&hZoom<1>, (void**)&oZoom[1]);
    const bool x = sm::HookM("Moon.Forsaken", "PlayerCamera", "get_MaxZoom", 0, (void*)&hZoom<2>, (void**)&oZoom[2]);
    rlog::Write("GAMEFX camera shake: %s, camera distance: %s", a ? "ready" : "NOT available", r && n && x ? "ready" : "NOT available");
}
}
