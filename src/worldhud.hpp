// WORLDHUD (2026-12-24). HUD pieces that belong to something in the world (pick-up and interaction prompts, enemy health bars, name
// plates, damage numbers, markers) were drawn on the one flat HUD sheet, so they all sat at the glass. The game places each of them with
// WorldProjectionSignals.Project(camera, world point -> x, y in 1080-line units). We
//   1. remember that point's depth and place (Project hook, tagged with who asked),
//   2. draw those pieces into sheets of their own: a piece's draw list starts with its own SetViewport, so its tag travels there as extra
//      width (kTag per sheet) and the render thread's viewport hook (hudsheet.hpp) picks the sheet,
//   3. let the headset side draw each sheet at its object's depth (xr_host.cpp DrawWorldHud).
// Sheet 1 = one thing at a time (prompt, gather bar, fishing), sheet 2 = many (bars, plates, numbers, markers).
// Main thread only, except where noted. Included inside main.cpp's anonymous namespace, before cheesehud.hpp.
namespace wh {
enum Kind { None, Prompt, Gather, Fishing, Bars, Plates, Numbers, Markers, KindN };
static const char* kName[KindN] = { "-", "prompt", "gather bar", "fishing", "enemy bars", "name plates", "numbers", "markers" };
struct Rec { float u, v, z; };
static std::vector<Rec> list[KindN]; static uint64_t stamp[KindN]{}; static uint64_t calls[KindN]{};
static Kind cur = None; static bool ready = false;
static std::unordered_map<void*, int> tagOf;   // UiRenderer -> sheet, refreshed every tick for every piece (addresses are reused)
static int recTag = 0; static std::atomic<uint64_t> tagged{0};

static int SheetOf(const std::string& n) {     // piece name without "Hud/" and "Box#1"
    if (n == "InteractionPrompt" || n == "GatherTimingBar" || n == "FishingHunt") return 1;
    if (n == "StatsWheel") return 3;             // the stamina wheel at the hero: as deep as the hero (JJ 2026-12-24)
    if (n == "EntityOverlay" || n == "FloatingNumbers" || n == "WorldIndicators") return 2;
    return 0;
}
static void SetPiece(Il2CppObject* mounted, int sheet) {
    static int off = -1;
    if (off == -1) { FieldInfo* f = g_il2cpp.class_get_field_from_name(mounted->klass, "Renderer"); off = f ? (int)g_il2cpp.field_get_offset(f) : -2; if (!f) rlog::Write("WORLDHUD Renderer field missing"); }
    if (off < 0 || !ready) return;
    if (void* r = *(void**)((uint8_t*)mounted + off)) tagOf[r] = sheet;
}
static int TagOfMounted(Il2CppObject* mounted) {
    static int off = -1;
    if (off == -1) { FieldInfo* f = g_il2cpp.class_get_field_from_name(mounted->klass, "Renderer"); off = f ? (int)g_il2cpp.field_get_offset(f) : -2; }
    if (off < 0) return 0;
    auto it = tagOf.find(*(void**)((uint8_t*)mounted + off)); return it == tagOf.end() ? 0 : it->second;
}

// WorldProjectionCamera, unboxed (offsets read from the game's metadata, re/meta.py)
struct Cam { uint8_t valid; uint8_t p0[3]; float vp[16]; Vec3 pos, fwd; uint8_t curved; uint8_t p1[3]; float pivotZ, amount, refW; };
static_assert(sizeof(Cam) == 0x6c, "WorldProjectionCamera layout");
static void Add(Kind k, const Cam* c, float x, float y, float z) {
    if (k == None || !c || c->refW < 1.0f || !(x == x) || !(y == y) || !(z == z)) return;
    if (stamp[k] != g_frameCounter) { stamp[k] = g_frameCounter; list[k].clear(); }
    if (list[k].size() < 32) list[k].push_back({ x / c->refW, y / 1080.0f, z });
    if (calls[k]++ == 0) rlog::Write("WORLDHUD first %s: at %.2f,%.2f of the screen, %.1f m from the camera", kName[k], x / c->refW, y / 1080.0f, z);
}
using fProj = bool (*)(const Cam*, Vec3*, float, float*, float*, const MethodInfo*); fProj oProj;
static bool hProj(const Cam* c, Vec3* w, float blend, float* x, float* y, const MethodInfo* m) {
    const bool ok = oProj(c, w, blend, x, y, m);   // leaves the curved-world point in *w
    if (cur != None && ok && c->valid) Add(cur, c, *x, *y, (w->x - c->pos.x) * c->fwd.x + (w->y - c->pos.y) * c->fwd.y + (w->z - c->pos.z) * c->fwd.z);
    return ok;
}
using fClamp = bool (*)(const Cam*, Vec3*, float, float, float, float, float, float*, float*, float*, float*, bool*, const MethodInfo*); fClamp oClamp;
static bool hClamp(const Cam* c, Vec3* w, float b, float ox, float oy, float mx, float my, float* x, float* y, float* ex, float* ey, bool* on, const MethodInfo* m) {
    const Kind was = cur, k = was == None ? Markers : was;
    const size_t n = stamp[k] == g_frameCounter ? list[k].size() : 0;
    cur = k; const bool ok = oClamp(c, w, b, ox, oy, mx, my, x, y, ex, ey, on, m); cur = was;
    if (stamp[k] == g_frameCounter && list[k].size() > n) {   // where the piece really is; an arrow at the edge for something off-screen stays at the glass
        Rec& r = list[k].back(); r.u = *x / c->refW; r.v = *y / 1080.0f; if (!*on) r.z = 0.0f;
    }
    return ok;
}
// where the hero stands: the game hands its position to the camera every frame
static Vec3 hero{}; static uint64_t heroStamp = 0;
using fHero = void (*)(Vec3*, void*, void*, void*, float, const MethodInfo*); fHero oHero;
static void hHero(Vec3* p, void* s, void* rd, void* up, float dt, const MethodInfo* m) { if (p) { hero = *p; heroStamp = g_frameCounter; sm::Hero(p); } oHero(p, s, rd, up, dt, m); }
struct As { Kind was; explicit As(Kind k) : was(cur) { cur = k; } ~As() { cur = was; } };
using f3 = void* (*)(void*, const Cam*, const MethodInfo*);                                             f3 oPrompt;
using fB = void* (*)(void*, const Cam*, bool, Vec3*, Il2CppObject*, const MethodInfo*);                 fB oBars;
using fG = void* (*)(void*, const Cam*, bool, Vec3*, bool, Vec3*, const MethodInfo*);                   fG oGather;
using fP = void* (*)(void*, const Cam*, void*, const MethodInfo*);                                      fP oFish, oPlates;
using fN = void* (*)(void*, void*, float, const Cam*, const MethodInfo*);                               fN oNum;
using fA = void* (*)(void*, const Cam*, Il2CppObject*, float, const MethodInfo*);                       fA oAlert;
static void* hPrompt(void* r, const Cam* c, const MethodInfo* m) { As a(Prompt); return oPrompt(r, c, m); }
static void* hBars(void* r, const Cam* c, bool h, Vec3* p, Il2CppObject* v, const MethodInfo* m) { As a(Bars); return oBars(r, c, h, p, v, m); }
static void* hGather(void* r, const Cam* c, bool h, Vec3* p, bool hw, Vec3* w, const MethodInfo* m) { As a(Gather); return oGather(r, c, h, p, hw, w, m); }
static void* hFish(void* r, const Cam* c, void* w, const MethodInfo* m) { As a(Fishing); return oFish(r, c, w, m); }
static void* hPlates(void* r, const Cam* c, void* f, const MethodInfo* m) { As a(Plates); return oPlates(r, c, f, m); }
static void* hNum(void* r, void* b, float now, const Cam* c, const MethodInfo* m) { As a(Numbers); return oNum(r, b, now, c, m); }
static void* hAlert(void* r, const Cam* c, Il2CppObject* v, float age, const MethodInfo* m) { As a(Markers); return oAlert(r, c, v, age, m); }

// drawing: the tag goes into the piece's own SetViewport; a tagged piece is never merged with its neighbours (merging drops its viewport)
using fRec = void (*)(void*, void*, void*, void*, float, float, int, int, bool, bool, const MethodInfo*); fRec oRec;
static void hRec(void* self, void* cb, void* dl, void* tx, float w, float h, int a, int b, bool pre, bool own, const MethodInfo* m) {
    auto it = tagOf.find(self); recTag = it == tagOf.end() ? 0 : it->second;
    oRec(self, cb, dl, tx, w, h, a, b, pre, own, m); recTag = 0;
}
struct RectF { float x, y, w, h; };
using fSVP = void (*)(void*, RectF*, const MethodInfo*); fSVP oSVP;
static void hSVP(void* cb, RectF* r, const MethodInfo* m) {
    if (recTag > 0 && r && hs::oVP && r->x == 0 && r->y == 0) { RectF t = *r; t.w += (float)(hs::kTag * recTag); tagged.fetch_add(1); oSVP(cb, &t, m); return; }
    oSVP(cb, r, m);
}
using fCR = bool (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*); fCR oCR;
static bool hCR(Il2CppObject* self, Il2CppObject* mounted, const MethodInfo* m) { const bool r = oCR(self, mounted, m); return r && TagOfMounted(mounted) == 0; }

static bool Hook(const char* ns, const char* cls, const char* meth, int params, void* h, void** o) {
    Il2CppClass* c = g_il2cpp.FindClassAnywhere(ns, cls); const MethodInfo* m = c ? FindMethod(c, meth, params) : nullptr;
    MH_STATUS s = m && m->methodPointer ? MH_CreateHook((void*)m->methodPointer, h, o) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (s == MH_OK) s = MH_EnableHook((void*)m->methodPointer);
    if (s != MH_OK) rlog::Write("WORLDHUD hook %s.%s FAILED (%d)", cls, meth, (int)s);
    return s == MH_OK;
}
static void Install() {
    static bool tried = false; if (tried) return; tried = true;
    const char* M = "Moon.CheeseUI.Machinery"; const char* U = "Moon.CheeseUI";
    const bool place = Hook(M, "WorldProjectionSignals", "Project", 5, (void*)hProj, (void**)&oProj) & Hook(M, "InteractionPromptSignals", "Place", 1, (void*)hPrompt, (void**)&oPrompt);
    int more = Hook(M, "WorldProjectionSignals", "ProjectClamped", 12, (void*)hClamp, (void**)&oClamp) + Hook(M, "EntityBarsSignals", "Motion", 4, (void*)hBars, (void**)&oBars)
        + Hook(M, "EntityPlatesSignals", "Motion", 2, (void*)hPlates, (void**)&oPlates) + Hook(M, "FloatingNumbersSignals", "Motion", 3, (void*)hNum, (void**)&oNum)
        + Hook(M, "GatherTimingBarSignals", "Place", 5, (void*)hGather, (void**)&oGather) + Hook(M, "FishingHuntSignals", "Place", 2, (void*)hFish, (void**)&oFish)
        + Hook(M, "WorldIndicatorsSignals", "AlertMotion", 3, (void*)hAlert, (void**)&oAlert);
    Hook("Moon.Forsaken", "HeroCameraTarget", "RuntimeUpdate", 5, (void*)hHero, (void**)&oHero);
    // nothing is moved to its own sheet unless every drawing hook is in: otherwise pieces would vanish
    const bool draw = place && Hook(U, "CheeseUIAPI", "CombineReady", 1, (void*)hCR, (void**)&oCR) && Hook(U, "UiRenderer", "Record", 9, (void*)hRec, (void**)&oRec)
        && Hook("UnityEngine.Rendering", "CommandBuffer", "SetViewport", 1, (void*)hSVP, (void**)&oSVP);
    ready = draw;
    rlog::Write("WORLDHUD prompts and markers at their object's depth: %s (%d/7 kinds of marker beside the prompt)", draw ? "ready" : "NOT available, they stay at the glass", more);
}
// what the headset needs to place this frame's sheets (a paused game stops asking for places, so the last answer stays valid)
static float heroZ = 0;
static void Fill(XrFramePose& p, const Vec3& cam, const Vec3& fwd) {
    p.anchors = 0;
    if (heroStamp) {   // keeps the last depth while the game does not move its camera (pages, cut scenes)
        const float z = (hero.x - cam.x) * fwd.x + (hero.y - cam.y) * fwd.y + (hero.z - cam.z) * fwd.z;
        if (heroStamp + 5 > g_frameCounter && z > 1.0f && z < 60.0f) heroZ = heroZ > 0 ? heroZ + (z - heroZ) * 0.1f : z;
        if (heroZ > 0) p.anchor[p.anchors++] = { 0.1f, 0.1f, heroZ, 3 };
    }
    uint64_t newest = 0; for (int k = Bars; k < KindN; k++) newest = stamp[k] > newest ? stamp[k] : newest;
    uint64_t one = 0; int oneK = 0; for (int k = Prompt; k <= Fishing; k++) if (stamp[k] > one) { one = stamp[k]; oneK = k; }
    for (int k = Prompt; k < KindN; k++) {
        if (k <= Fishing ? k != oneK : stamp[k] + 3 < newest) continue;
        for (const Rec& r : list[k]) { if (p.anchors >= XrFramePose::kAnchors) return; p.anchor[p.anchors++] = { r.u, r.v, r.z, k <= Fishing ? 1 : 2 }; }
    }
}
static void Stat() {
    std::string s; for (int k = Prompt; k < KindN; k++) if (calls[k]) { char b[96]; snprintf(b, sizeof b, " %s %zu (%.1f m)", kName[k], list[k].size(), list[k].empty() ? 0.0f : list[k][0].z); s += b; }
    if (heroZ > 0) { char b[48]; snprintf(b, sizeof b, " hero %.1f m", heroZ); s += b; }
    if (!s.empty()) rlog::Write("WORLDHUD now:%s | sheets drawn: prompt %llu, markers %llu, stamina wheel %llu, tagged lists %llu", s.c_str(), (unsigned long long)hs::drawn[1].load(), (unsigned long long)hs::drawn[2].load(), (unsigned long long)hs::drawn[3].load(), (unsigned long long)tagged.load());
}
}
