// HUDSIZE (2026-12-23). What you see of the HUD is not Unity canvases but the game's own "CheeseUI": every piece (vitals, equipment,
// toasts...) is drawn with a root matrix from CheeseUIAPI.ComputeRoot, scale = desktop height / 1080. The size slider scales each HUD
// piece's root about the screen edge that piece hangs on, so a piece shrinks into its own corner: nothing is cut or split.
// Pieces that point at something in the world (markers, floating numbers, prompts) and menus are left alone.
// Included inside main.cpp's anonymous namespace.
namespace ch {
struct Mat23 { float a, b, c, d, tx, ty; };
using fRoot = Mat23* (*)(Mat23*, Il2CppObject*, Il2CppObject*, Il2CppObject*, float, float, Mat23*, bool*, bool*, void**, float*, float*, float*, float*, bool*, const MethodInfo*);
fRoot oRoot = nullptr; std::atomic<float> size{1.0f}; int offId = -1, offDom = -1;
std::atomic<DWORD> hudTick{0}, menuTick{0};   // last time a gameplay HUD piece / a full menu page was laid out (only visible ones are)
static bool Recent(const std::atomic<DWORD>& t) { return t.load() && GetTickCount() - t.load() < 150; }
struct Info { const struct Anchor* a; bool hud, menu; int sheet; };
struct Anchor { const char* id; float x, y; };   // 0 = left / top, 1 = right / bottom
static const Anchor kAnchors[] = {
    { "PlayerVitals", 0, 0 }, { "EquipmentHud", 0, 1 }, { "PlayerMoney", 0, 1 }, { "PlayerDurability", 0, 1 }, { "PlayerTimeLocation", 1, 0 }, { "PlayerActivities", 1, 0 },
    { "PlayerToasts", 0.5f, 0 }, { "PlayerLootToasts", 1, 1 }, { "PartyPortraits", 0, 0 }, { "BossStats", 0.5f, 1 }, { "Subtitles", 0.5f, 1 }, { "ChatHistory", 0, 1 },
    { "NetworkStatus", 1, 0 }, { "OverlayTop", 0.5f, 0 }, { "OverlayQuest", 0.5f, 0 }, { "OverlaySide", 1, 0.5f }, { "OverlayBigSide", 1, 0.5f }, { "OverlayToast", 0.5f, 1 },
    { "PlagueOutbreak", 0.5f, 0 }, { "PlagueToasts", 0.5f, 0 }, { "CrucibleHud", 0.5f, 0 }, { "EncounterHud", 0.5f, 0 }, { "DuelHud", 0.5f, 0 }, { "WhisperToast", 0.5f, 1 }, { "CinematicSkip", 1, 1 },
};
static std::string Str(Il2CppObject* s) {   // System.String: length at 0x10, UTF-16 at 0x14
    std::string r; if (!s) return r; int n = *(int*)((uint8_t*)s + 0x10); const wchar_t* w = (const wchar_t*)((uint8_t*)s + 0x14);
    for (int i = 0; i < n && i < 80; i++) r += (char)w[i]; return r;
}
static Mat23* hRoot(Mat23* ret, Il2CppObject* self, Il2CppObject* m, Il2CppObject* cam, float scale, float refW, Mat23* def, bool* r1, bool* r2, void** rect, float* fx, float* fy, float* fw, float* fh, bool* isDef, const MethodInfo* mi) {
    Mat23* r = oRoot(ret, self, m, cam, scale, refW, def, r1, r2, rect, fx, fy, fw, fh, isDef, mi);
    if (!m || !r) return r;
    if (offId == -1) { FieldInfo *f = g_il2cpp.class_get_field_from_name(m->klass, "Id"), *g = g_il2cpp.class_get_field_from_name(m->klass, "Domain");
        offId = f && g ? (int)g_il2cpp.field_get_offset(f) : -2; if (g) offDom = (int)g_il2cpp.field_get_offset(g); }
    if (offId < 0 || offDom < 0) return r;
    static std::unordered_map<std::string, Info> known;   // by name: a few dozen pieces
    const std::string id = Str(*(Il2CppObject**)((uint8_t*)m + offId));
    auto it = known.find(id);
    if (it == known.end()) {
        const Anchor* a = nullptr;
        std::string n = id.substr(id.find('/') == std::string::npos ? 0 : id.find('/') + 1);   // "Hud/PlayerVitalsBox#1" -> "PlayerVitals"
        if (size_t h = n.find('#'); h != std::string::npos) n.resize(h);
        if (n.size() > 3 && n.compare(n.size() - 3, 3, "Box") == 0) n.resize(n.size() - 3);
        for (auto& k : kAnchors) if (n == k.id) a = &k;
        Info in{ a, n == "PlayerVitals" || n == "EquipmentHud", id.compare(0, 5, "Menu/") == 0 && n != "MenuGuide" && n != "MenuPrompt", wh::SheetOf(n) };
        it = known.emplace(id, in).first;
        rlog::Write("HUDPIECE '%s' (%s) at %.0f,%.0f scale %.2f -> %s", id.c_str(), Str(*(Il2CppObject**)((uint8_t*)m + offDom)).c_str(), r->tx, r->ty, r->a, a ? "sized by the slider" : in.sheet ? "belongs to the world" : "left alone");
    }
    wh::SetPiece(m, it->second.sheet);
    if (it->second.hud) hudTick.store(GetTickCount());
    if (it->second.menu) menuTick.store(GetTickCount());
    hs::screenW.store((int)lroundf(refW * scale)); hs::screenH.store((int)lroundf(1080.0f * scale));
    const float s = size.load();
    if (it->second.a && s < 0.999f) {
        const float ax = it->second.a->x * refW * scale, ay = it->second.a->y * 1080.0f * scale;
        r->a *= s; r->b *= s; r->c *= s; r->d *= s; r->tx = ax + (r->tx - ax) * s; r->ty = ay + (r->ty - ay) * s;
        if (isDef) *isDef = false;
    }
    return r;
}
// The live 3D characters (HUD portrait, inventory, realm page) are placed by desktop pixel: x = 2 * offset / picture width - 1. On our
// smaller eye picture they landed far off-screen. While an eye is drawn the offsets are scaled to that picture, then put back.
struct SlotFit {
    float* v = nullptr; int n = 0; float keep[24][2];
    explicit SlotFit(int w, int h) {
        static FieldInfo* f = nullptr; static bool tried = false;
        if (!tried) { tried = true; Il2CppClass* c = g_il2cpp.FindClassAnywhere("", "MoonRenderPipelineAsset"); f = c ? g_il2cpp.class_get_field_from_name(c, "CharPreviewProjOffsets") : nullptr;
            rlog::Write("PORTRAIT 3D character positions: %s", f ? "found" : "MISSING"); }
        const int sw = hs::screenW.load(), sh = hs::screenH.load();
        if (!f || !fit.load() || sw < 64 || sh < 64 || w < 64 || h < 64) return;
        Il2CppArray* a = nullptr; g_il2cpp.field_static_get_value(f, &a); if (!a || a->max_length == 0 || a->max_length > 24) return;
        v = reinterpret_cast<float*>((uint8_t*)a + 0x20); n = (int)a->max_length;   // Vector3[]
        for (int i = 0; i < n; i++) { keep[i][0] = v[i * 3]; keep[i][1] = v[i * 3 + 1]; v[i * 3] *= (float)w / sw; v[i * 3 + 1] *= (float)h / sh; }
    }
    ~SlotFit() { for (int i = 0; i < n; i++) { v[i * 3] = keep[i][0]; v[i * 3 + 1] = keep[i][1]; } }
    static inline std::atomic<bool> fit{true};
};
// Pages still made the old way (dialogue, shops, ...) are plain Unity canvases: they never reach the separate HUD layer. While the HUD is
// away, look for one: any active root canvas on the UI camera that is not part of the player's HUD / overlay.
static bool OtherPageOpen() {
    static DWORD at = 0; static bool found = false; const DWORD now = GetTickCount();
    if (Recent(hudTick)) { at = now - 150; found = false; return false; }   // first look 50 ms after the HUD went away
    if (now - at < (found ? 500u : 200u)) return found;
    at = now;
    static Il2CppClass* cv = g_il2cpp.FindClassAnywhere("UnityEngine", "Canvas"); static Il2CppClass* cb = Core("UnityEngine", "Behaviour");
    static const MethodInfo *mRoot = FindMethod(cv, "get_isRootCanvas", 0), *mMode = FindMethod(cv, "get_renderMode", 0), *mAct = FindMethod(cb, "get_isActiveAndEnabled", 0);
    if (!cv || !mRoot || !mMode || !mAct) return false;
    Il2CppArray* a = FindAll(cv); std::string who; bool f = false;
    for (uintptr_t i = 0; a && i < a->max_length && !f; i++) {
        Il2CppObject* o = ArrData(a)[i]; if (!IsUnityObjAlive(o)) continue;
        bool act = false, root = false; int mode = 2;
        InvokeRetValue(mAct, o, nullptr, act); if (!act) continue;
        InvokeRetValue(mRoot, o, nullptr, root); if (!root) continue;
        InvokeRetValue(mMode, o, nullptr, mode); if (mode != 1) continue;   // 1 = drawn by a camera
        const std::string p = PathOf(o);
        if (p.find("playerHUD(Clone)") == std::string::npos && p.find("playerOverlay(Clone)") == std::string::npos) { f = true; who = p; }
    }
    if (f != found) { static int n = 0; if (n++ < 30) rlog::Write("HUDROUTE other page: %s", f ? who.c_str() : "closed"); }
    return found = f;
}
static void Install() {
    static bool tried = false; if (tried) return; tried = true;
    wh::Install(); hm::Install();
    Il2CppClass* c = g_il2cpp.FindClassAnywhere("Moon.CheeseUI", "CheeseUIAPI");
    const MethodInfo* m = c ? FindMethod(c, "ComputeRoot", 13) : nullptr;
    MH_STATUS h = m ? MH_CreateHook((void*)m->methodPointer, (void*)hRoot, (void**)&oRoot) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (h == MH_OK) h = MH_EnableHook((void*)m->methodPointer);
    rlog::Write("HUDSIZE hook on the game's HUD pieces: %d", (int)h);
}
}
