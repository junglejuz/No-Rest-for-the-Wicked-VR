// STEREO REBUILD, the part that needs the running game (rebuild.hpp does the work; tools/test_rebuild.cpp tests it). Included by main.cpp.
//   Begin() decides each frame which eye the game draws; hDlss labels that eye before the graphics card can reach it (the game submits
//   inside View.Render, so after the call would be too late); hNudge gives each eye its own full sub-pixel pattern; hEval sits on the DLSS call.
namespace rbl {
std::atomic<int> role{0};        // 0 eyes take turns, 1 left always drawn, 2 right always drawn (tests)
std::atomic<bool> ownNudge{true}, wantCheck{false};
struct Plan { bool on = false, skip = false, check = false; int draw = 0; };   // skip = the other eye is not drawn at all
static Plan plan; static int eyeNow = -1; static Il2CppObject* viewNow = nullptr;
static int lastDrawn = 1; static uint32_t count[2] = {}; static uint64_t frame = 0, drawnAt[2] = {}, nextId = 1; static double lastVP[2][16];
static Vec3 off[2]; static rb::Job job; static bool haveJob = false;
static int pauses = 0; static uint64_t notBefore = 0, runFrom = 0;   // each failure waits longer before the next try, so a fault never costs the frame rate
static bool running = false; static uint64_t probeFrom = 0, matchedFrom = 0, failsFrom = 0; static bool evalHook = false, dlssHook = false, nudgeHook = false, told = false;
static std::string state = "Both eyes drawn";
static const int kV = 0xb8, kPJ = 0x138, kP = 0x278;   // MoonRenderPipelineView, checked against the field names in Install()

using fEval = int (*)(ID3D11DeviceContext*, void*, rb::NgxParams*, void*); static fEval oEval;
static int hEval(ID3D11DeviceContext* c, void* h, rb::NgxParams* p, void* cb) { return rb::Evaluate(c, p, [&] { return oEval(c, h, p, cb); }); }
using fNudge = void (*)(float*, float*, int, int, const MethodInfo*); static fNudge oNudge;
static void hNudge(float* x, float* y, int i, int n, const MethodInfo* m) {
    if (plan.on && eyeNow >= 0 && ownNudge.load() && n > 0) i = (int)(count[eyeNow] % 100000u) + (eyeNow ? n / 2 : 0);
    oNudge(x, y, i, n, m);
}
using fDlss = void (*)(void*, void*, void*, void*, void*, void*, uint64_t, int, int, void*, void*, const MethodInfo*); static fDlss oDlss;
static void hDlss(void* self, void* ctx, void* scene, void* mv, void* depth, void* target, uint64_t nudge, int w, int h, void* rect, void* cam, const MethodInfo* m) {
    if (plan.on && eyeNow >= 0 && viewNow) {
        const uint8_t* b = (const uint8_t*)viewNow; const int e = eyeNow; rb::Job j;
        const float *V = (const float*)(b + kV), *PJ = (const float*)(b + kPJ), *P = (const float*)(b + kP); double pj[16];
        for (int i = 0; i < 16; i++) { j.V[i] = V[i]; j.P[i] = P[i]; pj[i] = PJ[i]; }
        rb::Mul(j.V, j.P, j.VP);
        const uint64_t gap = frame - drawnAt[e];
        j.fresh = !drawnAt[e] || gap > 3; j.age = j.fresh ? 1 : (int)gap;
        memcpy(j.prevVP, j.fresh ? j.VP : lastVP[e], sizeof j.prevVP); memcpy(lastVP[e], j.VP, sizeof j.VP); drawnAt[e] = frame; count[e]++;
        if (e == plan.draw && fabs(j.P[11]) > 1e-6) {
            float n[2]; memcpy(n, &nudge, 8);
            j.id = nextId++; j.eye = e; j.jx = n[0] * w * 0.5f; j.jy = n[1] * h * 0.5f;
            j.ju = (pj[8] - j.P[8]) / j.P[11] * 0.5; j.jv = -(pj[9] - j.P[9]) / j.P[11] * 0.5;
            for (int i = 0; i < 2; i++) { j.off[i][0] = off[i].x; j.off[i][1] = off[i].y; j.off[i][2] = off[i].z; }
            j.rebuild = plan.skip; j.check = plan.check; job = j; haveJob = true; rb::Push(j);
            if (!told) { told = true; rlog::Write("REBUILD camera: lens %.4f %.4f, depth %.6f %.4f, nudge %.4f %.4f px = %.4f %.4f px of picture, eyes %.4f apart", j.P[0], j.P[5], j.P[10], j.P[14], j.jx, j.jy, j.ju * w, j.jv * h, off[1].x - off[0].x); }
        }
    }
    oDlss(self, ctx, scene, mv, depth, target, nudge, w, h, rect, cam, m);
}
static bool Install() {
    static bool tried = false;
    if (!tried) {
        tried = true;
        int bad = 0; const struct { const char* n; int o; } f[] = { {"m_viewMatrix", kV}, {"m_projMatrixGPU", kPJ}, {"m_nonJitteredProjMatrixGPU", kP} };
        for (auto& x : f) { FieldInfo* i = g_il2cpp.class_get_field_from_name(g_u.cView, x.n); if (!i || (int)g_il2cpp.field_get_offset(i) != x.o) bad++; }
        dlssHook = !bad && sm::HookM("Moon.Rendering", "DLSS", "Render", 10, (void*)&hDlss, (void**)&oDlss);
        nudgeHook = sm::HookM("FidelityFX.FSR3", "Fsr3Upscaler", "GetJitterOffset", 4, (void*)&hNudge, (void**)&oNudge);
        rlog::Write("REBUILD game parts: camera fields %s, DLSS step %s, sub-pixel pattern %s", bad ? "MOVED (game update?)" : "found", dlssHook ? "found" : "NOT found", nudgeHook ? "found" : "NOT found");
    }
    static uint64_t next = 0;
    if (dlssHook && !evalHook && frame >= next) {
        next = frame + 60; HMODULE ngx = GetModuleHandleA("_nvngx.dll"); void* p = ngx ? (void*)GetProcAddress(ngx, "NVSDK_NGX_D3D11_EvaluateFeature") : nullptr;
        if (p) { MH_STATUS s = MH_CreateHook(p, (void*)&hEval, (void**)&oEval); if (s == MH_OK) s = MH_EnableHook(p); evalHook = s == MH_OK; if (!evalHook) next = ~0ull; rlog::Write("REBUILD NVIDIA's DLSS call: %s (%d)", evalHook ? "hooked" : "NOT hooked", (int)s); }
    }
    return dlssHook && evalHook;
}
static void Leave() { if (plan.on) { plan = {}; { std::lock_guard<std::mutex> l(rb::mtx); rb::jobs.clear(); } running = false; probeFrom = 0; drawnAt[0] = drawnAt[1] = 0; } }
// each frame before the eyes. wanted = chosen in the panel; possible = this is a normal gameplay frame with two eye views.
static void Begin(bool wanted, bool possible) {
    frame++; haveJob = false; eyeNow = -1;
    if (!wanted) { Leave(); state = "Both eyes drawn"; return; }
    if (!possible) { Leave(); return; }   // a page, a film, a self-check: both eyes as usual, back to one afterwards
    if (rb::ready.load() == 0) if (void* t = GetNativeTexPtr(g_eyeRT[0])) { ID3D11Device* d = nullptr; ((ID3D11Resource*)t)->GetDevice(&d); if (d) { rb::Prepare(d); d->Release(); } }
    if (!Install() || rb::ready.load() != 2) {
        Leave(); static uint64_t since = 0; if (!since) since = frame;
        state = rb::ready.load() < 0 || (oDlss == nullptr) ? "Rebuild not available here" : frame - since > 600 ? "Rebuild needs the game's DLSS switched on" : "Rebuild is getting ready"; return;
    }
    if (!plan.on) { plan = {}; plan.on = true; running = false; probeFrom = frame; matchedFrom = rb::usable.load(); }
    const int r = role.load(); plan.draw = r == 1 ? 0 : r == 2 ? 1 : lastDrawn ^ 1;
    if (running && frame - runFrom > 900) pauses = 0;
    if (!running && frame >= notBefore && rb::usable.load() > matchedFrom + 3) { running = true; runFrom = frame; failsFrom = rb::failed.load(); rlog::Write("REBUILD running: one eye drawn per picture (%s)", r == 0 ? "taking turns" : r == 1 ? "always the left" : "always the right"); }
    if (running && rb::failed.load() > failsFrom + 8) { running = false; probeFrom = frame; matchedFrom = rb::usable.load(); pauses++; notBefore = frame + (90ull << (pauses < 6 ? pauses : 6)); rlog::Write("REBUILD paused, both eyes drawn, next try in %llu pictures: %s", (unsigned long long)(notBefore - frame), rb::why); }
    state = running ? "Stereo Rebuild running" : pauses > 1 ? "Rebuild failed, both eyes drawn" : frame - probeFrom > 300 ? rb::lastEval.load() + 2000 > GetTickCount() ? "Rebuild cannot read the game, both eyes drawn" : "Rebuild needs the game's DLSS switched on" : "Rebuild is getting ready";
    plan.check = running && wantCheck.exchange(false); plan.skip = running && !plan.check;
}
static bool Draw(int eye) { return !plan.skip || eye == plan.draw; }
static void Before(int eye, Il2CppObject* view, Il2CppObject* left, Il2CppObject* right) {
    // the drifting cloud shadows belong to a view: hand them on from whichever eye was drawn last
    if (plan.on && lastDrawn != eye) SyncCloudShadows(lastDrawn ? right : left, lastDrawn ? left : right);
    eyeNow = eye; viewNow = view;
}
static void After(int eye) { eyeNow = -1; viewNow = nullptr; lastDrawn = eye; }
static void Command(const std::string& a) {
    char k[32] = ""; int v = 0; const int n = sscanf_s(a.c_str(), "%31s %d", k, (unsigned)sizeof k, &v); if (n < 1) return;
    if (!strcmp(k, "check")) wantCheck.store(true); else if (n < 2) return;
    else if (!strcmp(k, "role")) role.store(v); else if (!strcmp(k, "nudge")) ownNudge.store(v != 0); else if (!strcmp(k, "objects")) rb::objFix.store(v != 0);
    else { vrc_recon_cmd(("recon " + a).c_str()); return; }
    rlog::Write("SWITCH rebuild %s", a.c_str());
}
static void Stat() {
    if (!plan.on) return;
    static uint64_t e0 = 0, r0 = 0, f0 = 0, u0 = 0; const uint64_t e = rb::evals, r = rb::rebuilt, f = rb::failed, u = rb::unmatched;
    rlog::Write("REBUILD %s: %llu rebuilt, %llu refused (%s), DLSS calls %llu, %llu not recognised | moving things %.1f %% of the picture (%s), order %d", state.c_str(), (unsigned long long)(r - r0), (unsigned long long)(f - f0), rb::why,
                (unsigned long long)(e - e0), (unsigned long long)(u - u0), rb::movingShare.load(), !rb::objFix ? "off" : rb::trust ? "followed" : "not trusted", role.load());
    e0 = e; r0 = r; f0 = f; u0 = u; if (rb::ready.load() == 2 && running) rlog::Write("%s", vrc_recon_diag());
}
}
