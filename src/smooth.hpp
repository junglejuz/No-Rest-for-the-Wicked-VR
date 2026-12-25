// SMOOTH MOTION (2026-12-24, second version after JJ: "still juddering"). tools/cushion_model2.py has the numbers behind every part.
//   cushion   every game frame moves the world by exactly ONE headset tick. A frame that takes too long starts the next ones late, and those catch
//             up; the headset side shows pairs a few ticks after their own tick, so a late one is not noticed (xr_host.cpp WaitTick, PickSlot).
//             Only when the game falls more than `cushion` ticks behind does it skip ticks (the step is then as long as the skip).
//   simclock  the game shows its 60 Hz simulation at a moment it works out from wall time; that moment wobbles by itself and more so while
//             catching up. After its own calculation (ViewTimingSyncAPI) we move the moment on by exactly this frame's time, with a slow correction.
//   lead      the camera follows where the hero was one frame EARLIER. Harmless with equal steps; on a skipped tick the camera moves with the
//             previous frame's step. The target is moved on by the missing part, only on such frames and only once the run itself proved it (auto).
//   cores     optional: ask Windows to prefer the processor half with the big cache (a soft request, CPU sets).
// THIRD VERSION (2026-12-24, JJ: any rate is fine, it must not stutter). Measured in H5 motion.csv: the WHOLE game (simulation, hero, camera) moves
//   by a time step one frame AFTER we hand it over. So a picture shows the world at the tick of the frame BEFORE it, and was shown at the wrong
//   moment whenever steps differ, i.e. always below 90. `moment 1`: the picture is labelled with the tick it really shows (`due`) and the headset
//   side shows it exactly then. Cushion 0 now: the catch-up ran ~15 single steps and then jumped 4 ticks. Lead 0: the camera was never apart from
//   the hero. No rate limit of any kind. tools/test_flow.cpp has the numbers.
// The biggest fault was elsewhere: unfinished pictures reached the headset (xr_host.cpp DONE CHECK, `donecheck 0|1`).
// Live: `smooth 0|1` (0 = the game's own way), `cushion 0..3`, `simclock 0|1`, `lead 0|1|2` (2 = automatic), `hold -1..4`, `fpslock 1..3`,
//       `cores 0|1|2`, `motiondump`, `motiontest`; the same in the panel's TESTS tab.
namespace sm {
std::atomic<bool> on{true}; std::atomic<int> step{1}, cushion{0}, simClock{1}, lead{0}, cores{0}, moment{1};
static uint64_t due = 0;   // the headset tick whose world this frame's picture shows
static uint64_t lastTick = 0, tick = 0, pairsSeen = 0; static bool latched = false; static uint64_t fed = 0, skippedTicks = 0;
static int stepNow = 1, stepPrev = 1;             // headset ticks this game frame and the one before moved
static double waitMs = 0, busyMs = 0; static LARGE_INTEGER frameStart{}, qf{};
struct Rec { uint64_t frame, tick; int late; float dtGame, dtUsed, dtUnity, waitMs, busyMs, simGame, simShown; int simFrame; Vec3 cam, hero; };
static Rec ring[90 * 60]; static uint64_t recs = 0, saved = 0; static Rec now{};
static float wait1 = 0;
static double Ms(const LARGE_INTEGER& a, const LARGE_INTEGER& b) { return (b.QuadPart - a.QuadPart) * 1000.0 / (double)qf.QuadPart; }
static float Dist(const Vec3& a, const Vec3& b) { const float x = b.x - a.x, y = b.y - a.y, z = b.z - a.z; return sqrtf(x * x + y * y + z * z); }

using fDt = void (*)(double, const MethodInfo*); fDt oDt;
static void hDt(double v, const MethodInfo* m) {   // very start of a game frame, before Unity's clock
    latched = false; wait1 = 0; stepPrev = stepNow; stepNow = 1; now = {}; now.frame = g_frameCounter; now.dtGame = (float)v;
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    const bool drew = g_vrPairs != pairsSeen; pairsSeen = g_vrPairs;   // loading and menus without a VR picture run free, as before
    if (on.load() && drew && g_vrEnabled.load() && g_xr.IsReady()) {
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
        uint64_t t = 0; double period = 0; int late = 0;
        if (g_xr.WaitTick(t, period, step.load(), cushion.load(), 40, late)) {
            QueryPerformanceCounter(&b); wait1 = (float)Ms(a, b); waitMs += wait1; now.late = late;
            const uint64_t n = t - lastTick; due = moment.load() && lastTick && t > lastTick && n <= 8 ? lastTick + 1 : t;
            if (lastTick && t > lastTick && n <= 8) { v = n * period; stepNow = (int)n; fed++; skippedTicks += n - step.load() < 8 ? n - step.load() : 0; }
            lastTick = tick = t; latched = true;
        }
    }
    QueryPerformanceCounter(&frameStart);
    now.dtUsed = (float)v; oDt(v, m);
}

// ViewTimingSyncAPI (offsets read from the game's metadata and code): +48 previous / +54 current sample point {int frames, float part, bool clamped},
// in 60 Hz simulation frames BEFORE the newest one; +80 this frame's game time in seconds. Frame number at frame+28.
struct SimClock {
    double shown = 0; bool have = false; uint64_t snaps = 0;
    // newest = newest simulation frame, off = what the game wants to show (frames before newest), dt = seconds this frame. Returns our offset.
    double Next(double newest, double off, double dt) {
        off = off < 0 ? 0 : off > 5.9 ? 5.9 : off; const double want = newest - off;
        if (!have || !(dt >= 0) || dt > 0.12 || fabs(shown + dt * 60 - want) > 4.0) { shown = want; have = true; snaps++; return off; }
        shown += dt * 60; const double e = (want - shown) * 0.01, cap = 0.02 * dt * 60; shown += e > cap ? cap : e < -cap ? -cap : e;
        double o = newest - shown; if (o > 4.9) { o = 4.9; shown = newest - o; } if (o < 0) { o = 0; shown = newest; }
        return o;
    }
};
static SimClock clk;
static void PutSample(uint8_t* p, double off) { if (off < 0) off = 0; if (off > 5.99) off = 5.99; const int f = off >= 5 ? 5 : (int)off; *(int*)p = f; *(float*)(p + 4) = (float)(off - f); p[8] = 0; }
using fView = void (*)(uint8_t*, uint8_t*, const MethodInfo*); fView oView;
static void hView(uint8_t* self, uint8_t* frame, const MethodInfo* m) {
    oView(self, frame, m);
    if (!self || !frame) return;
    const double off = *(int*)(self + 0x54) + (double)*(float*)(self + 0x58); const int newest = *(int*)(frame + 0x28); const double dt = *(double*)(self + 0x80);
    now.dtUnity = (float)dt; now.simFrame = newest; now.simGame = now.simShown = (float)off;
    if (!on.load() || !simClock.load() || !latched) { clk.have = false; return; }
    const double was = clk.shown; const bool had = clk.have; const uint64_t snaps = clk.snaps; const double o = clk.Next(newest, off, dt);
    now.simShown = (float)o; if (!had || clk.snaps != snaps) return;   // just picked up the game's own moment
    PutSample(self + 0x48, newest - was); PutSample(self + 0x54, o);
}

// is the hero position the camera gets one frame old? Only frames with a different step than the one before can tell.
static double errNow = 0, errLate = 0; static int votes = 0; static Vec3 heroPrev{}; static float heroTickSpeed = 0; static uint64_t heroFrame = 0; static uint64_t leads = 0;
static bool LeadProven() { return votes >= 12 && errLate < errNow * 0.5; }
static void Hero(Vec3* p) {
    if (heroFrame == g_frameCounter) return;
    const bool next = heroFrame + 1 == g_frameCounter; heroFrame = g_frameCounter; const Vec3 raw = *p; now.hero = raw;
    const float d = Dist(heroPrev, raw);
    if (next && latched && d < 1.0f) {
        if (stepNow != stepPrev && heroTickSpeed > 0.01f) {
            errNow += fabsf(d - heroTickSpeed * stepNow); errLate += fabsf(d - heroTickSpeed * stepPrev); votes++;
            if (votes > 400) { votes /= 2; errNow *= 0.5; errLate *= 0.5; }
        } else if (stepNow == stepPrev) heroTickSpeed += (d / stepNow - heroTickSpeed) * 0.2f;
        const int L = lead.load();
        if (on.load() && stepNow != stepPrev && stepPrev > 0 && (L == 1 || (L == 2 && LeadProven()))) {
            const float k = (float)(stepNow - stepPrev) / (float)stepPrev;
            p->x += (raw.x - heroPrev.x) * k; p->y += (raw.y - heroPrev.y) * k; p->z += (raw.z - heroPrev.z) * k; leads++;
        }
    }
    heroPrev = raw;
}

static bool SetCores(int mode) {   // 0 all, 1 the half with the biggest level 3 cache, 2 the same but one per core
    ULONG need = 0; GetSystemCpuSetInformation(nullptr, 0, &need, GetCurrentProcess(), 0); std::vector<uint8_t> b(need + 1);
    if (!need || !GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)b.data(), need, &need, GetCurrentProcess(), 0)) return false;
    DWORD ln = 0; GetLogicalProcessorInformationEx(RelationCache, nullptr, &ln); std::vector<uint8_t> q(ln + 1);
    if (!GetLogicalProcessorInformationEx(RelationCache, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)q.data(), &ln)) return false;
    KAFFINITY big = 0; DWORD best = 0, other = 0;
    for (DWORD o = 0; o < ln;) { auto* r = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(q.data() + o); o += r->Size; if (r->Cache.Level != 3) continue; if (r->Cache.CacheSize > best) { other = best; best = r->Cache.CacheSize; big = r->Cache.GroupMask.Mask; } else if (r->Cache.CacheSize < best) other = r->Cache.CacheSize; }
    std::vector<ULONG> ids; uint64_t coresSeen = 0;
    if (mode > 0) {
        if (!other || !big) return false;   // no processor half with a bigger cache here
        for (ULONG o = 0; o < need;) { auto* s = (PSYSTEM_CPU_SET_INFORMATION)(b.data() + o); o += s->Size; const auto& c = s->CpuSet; if (c.Group || !(big >> c.LogicalProcessorIndex & 1)) continue;
            if (mode == 2) { if (coresSeen >> (c.CoreIndex & 63) & 1) continue; coresSeen |= 1ull << (c.CoreIndex & 63); } ids.push_back(c.Id); }
        if (ids.empty()) return false;
    }
    return SetProcessDefaultCpuSets(GetCurrentProcess(), ids.empty() ? nullptr : ids.data(), (ULONG)ids.size()) != 0;
}
static void Cores(int m) { const bool ok = SetCores(m); if (ok) cores.store(m); rlog::Write("SWITCH processor %s: %s", m == 0 ? "all cores" : m == 1 ? "big-cache half" : "big-cache half, one per core", ok ? "ok" : "not possible on this PC"); }

// after both eyes: remember where the camera was for this tick. Standing still is not kept, so the ring holds the last minute of real movement.
static void EndRender(const Vec3& cam, bool gameplay) {
    static Vec3 last{}; static int still = 99;
    LARGE_INTEGER b; QueryPerformanceCounter(&b); const float busy = qf.QuadPart && frameStart.QuadPart ? (float)Ms(frameStart, b) : 0; busyMs += busy;
    still = Dist(last, cam) > 0.004f ? 0 : still + 1; last = cam;
    if (!gameplay || still > 30) return;
    now.tick = tick; now.waitMs = wait1; now.busyMs = busy; now.cam = cam; ring[recs++ % _countof(ring)] = now;
}
static bool HookM(const char* ns, const char* cls, const char* meth, int params, void* h, void** o) {
    Il2CppClass* c = g_il2cpp.FindClassAnywhere(ns, cls); const MethodInfo* m = c ? FindMethod(c, meth, params) : nullptr;
    MH_STATUS s = m && m->methodPointer ? MH_CreateHook((void*)m->methodPointer, h, o) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (s == MH_OK) s = MH_EnableHook((void*)m->methodPointer);
    return s == MH_OK;
}
static void Install() {
    static bool tried = false; if (tried) return; tried = true;
    const bool a = HookM("UnityEngine", "Time", "set_deltaTimeOverride", 1, (void*)&hDt, (void**)&oDt);
    const bool b = HookM("Moon.TheLoop", "ViewTimingSyncAPI", "UpdateViewSynchronizationTimings", 1, (void*)&hView, (void**)&oView);
    rlog::Write("SMOOTH game frames on the headset's clock: %s, steady simulation clock: %s", a ? "ready" : "NOT available", b ? "ready" : "NOT available");
}

// how even were the steps, tick for tick, while things moved. Field by field over the frames since `from`.
struct Even { int k = 0; double sum = 0, err = 0; float worst = 0; double Pct() const { return sum > 0 ? 100 * err / sum : 0; } };
static Even Score(uint64_t from, int what) {   // 0 camera, 1 hero position, 2 camera per PREVIOUS step, 3 simulation moment shown
    Even r; float prev = -1; if (recs - from > _countof(ring)) from = recs - _countof(ring);
    for (uint64_t i = from + 2; i < recs; i++) {
        const Rec &z = ring[(i - 2) % _countof(ring)], &a = ring[(i - 1) % _countof(ring)], &b = ring[i % _countof(ring)]; const uint64_t n = what == 2 ? a.tick - z.tick : b.tick - a.tick;
        if (b.frame != a.frame + 1 || a.frame != z.frame + 1 || !n || n > 8) { prev = -1; continue; }
        const float d = what == 1 ? Dist(a.hero, b.hero) : what == 3 ? fabsf((float)(b.simFrame - a.simFrame) - (b.simShown - a.simShown)) * 0.1f : Dist(a.cam, b.cam), v = d / (float)n;
        if (prev > 0.005f && v < 1.0f) { r.sum += prev; const float e = fabsf(v - prev); r.err += e; if (e / prev > r.worst) r.worst = e / prev; r.k++; }
        prev = v;
    }
    return r;
}
static std::string Setup() {
    char b[160]; const int L = lead.load();
    if (!on.load()) return "the game's own way";
    snprintf(b, sizeof b, "right moment %d, cushion %d, steady clock %d, lead %s, every %d tick, cores %d", moment.load(), cushion.load(), simClock.load(), L == 2 ? (LeadProven() ? "auto(on)" : "auto(off)") : L ? "1" : "0", step.load(), cores.load()); return b;
}
static void Report(const char* tag, uint64_t from) {
    const Even c = Score(from, 0), h = Score(from, 1), l = Score(from, 2), s = Score(from, 3); int late[5] = {}; const uint64_t f = recs - from > _countof(ring) ? recs - _countof(ring) : from;
    for (uint64_t i = f; i < recs; i++) { const int x = ring[i % _countof(ring)].late; late[x < 0 ? 0 : x > 4 ? 4 : x]++; }
    rlog::Write("%s [%s]: %d moving frames, uneven: camera %.1f %% (worst %.0f %%; as shown with right moment %.1f %%), hero %.1f %%, simulation moment %.1f %% | started late by 0/1/2/3/4+ ticks: %d/%d/%d/%d/%d | hero one frame old: %s (%d votes, %.2f vs %.2f), corrected %llu, clock restarts %llu",
                tag, Setup().c_str(), c.k, c.Pct(), c.worst * 100, l.Pct(), h.Pct(), s.Pct(), late[0], late[1], late[2], late[3], late[4], LeadProven() ? "yes" : "no / unknown", votes, errLate, errNow, (unsigned long long)leads, (unsigned long long)clk.snaps);
}
static void Dump() {
    FILE* f = nullptr; CreateDirectoryA(g_captureDir.c_str(), nullptr); if (recs == saved || fopen_s(&f, (g_captureDir + "\\motion.csv").c_str(), "w") || !f) return;
    fprintf(f, "frame,tick,late,dt_game,dt_used,dt_unity,wait_ms,busy_ms,sim_frame,sim_off_game,sim_off_shown,x,y,z,hx,hy,hz\n"); const uint64_t n = recs < _countof(ring) ? recs : _countof(ring);
    for (uint64_t i = recs - n; i < recs; i++) { const Rec& r = ring[i % _countof(ring)]; fprintf(f, "%llu,%llu,%d,%.6f,%.6f,%.6f,%.2f,%.2f,%d,%.4f,%.4f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f\n", (unsigned long long)r.frame, (unsigned long long)r.tick, r.late, r.dtGame, r.dtUsed, r.dtUnity, r.waitMs, r.busyMs, r.simFrame, r.simGame, r.simShown, r.cam.x, r.cam.y, r.cam.z, r.hero.x, r.hero.y, r.hero.z); }
    fclose(f); saved = recs; rlog::Write("MOTION last %llu moving frames written to motion.csv", (unsigned long long)n);
}

// THE TIMED TEST (TESTS tab): JJ runs around, every way takes its turn twice, the log gets one score line each, then everything goes back.
struct Way { const char* name; bool on; int cushion, clock, lead, step, cores; bool done; int moment = 0; };
static const Way kWays[] = { { "right moment", true, 0, 1, 0, 1, 0, true, 1 }, { "before: catch up, then jump", true, 2, 1, 2, 1, 0, true }, { "newest tick, old label", true, 0, 1, 0, 1, 0, true }, { "game's own way", false, 0, 0, 0, 1, 0, false },
                             { "right moment + big cache", true, 0, 1, 0, 1, 1, true, 1 }, { "right moment + big cache, one per core", true, 0, 1, 0, 1, 2, true, 1 }, { "right moment, half rate", true, 0, 1, 0, 2, 0, true, 1 } };
static void Use(const Way& w) { on.store(w.on); cushion.store(w.cushion); simClock.store(w.clock); lead.store(w.lead); step.store(w.step); moment.store(w.moment); g_xr.SetHold(w.on ? -1 : 0); g_xr.SetDoneCheck(w.done); if (cores.load() != w.cores) Cores(w.cores); }
static Way Current() { return { "", on.load(), cushion.load(), simClock.load(), lead.load(), step.load(), cores.load(), g_xr.DoneCheck(), moment.load() }; }
static std::atomic<bool> testWanted{false}; static int phase = -1; static Way before{}; static ULONGLONG phaseAt = 0; static uint64_t phaseFrom = 0, phasePairs = 0, phaseUnf = 0; static bool settled = false;
constexpr ULONGLONG kSettleMs = 1500, kPhaseMs = 7500;
static void TestTick(bool panelOpen) {   // main thread, every game frame
    const ULONGLONG t = GetTickCount64(); const int N = (int)_countof(kWays);
    if (testWanted.load() && phase < 0 && !panelOpen) { testWanted.store(false); before = Current(); phase = 0; phaseAt = t; settled = false; Use(kWays[0]); rlog::Write("MOTIONTEST start: %d ways, twice, %.0f s", N, 2 * N * kPhaseMs / 1000.0); return; }
    if (phase < 0) return;
    if (panelOpen) { Use(before); phase = -1; rlog::Write("MOTIONTEST stopped (panel opened), settings restored"); return; }
    if (!settled && t - phaseAt >= kSettleMs) { settled = true; phaseFrom = recs; phasePairs = g_vrPairs; phaseUnf = g_xr.Unfinished(); }
    if (t - phaseAt < kPhaseMs) return;
    const int w = phase < N ? phase : 2 * N - 1 - phase;   // second round backwards
    char tag[160]; snprintf(tag, sizeof tag, "MOTIONTEST %d/%d %s, unfinished %llu%s, %.1f pairs/s", phase + 1, 2 * N, kWays[w].name, (unsigned long long)(g_xr.Unfinished() - phaseUnf), kWays[w].done ? " (held back)" : " (SHOWN)", (g_vrPairs - phasePairs) * 1000.0 / (double)(t - phaseAt - kSettleMs)); Report(tag, phaseFrom);
    if (++phase >= 2 * N) { Use(before); phase = -1; rlog::Write("MOTIONTEST done, settings restored"); Dump(); return; }
    Use(kWays[phase < N ? phase : 2 * N - 1 - phase]); phaseAt = t; settled = false;
}

// every 5 s
static void Stat(double secs) {
    static uint64_t seen = 0, pf = 0, ps = 0, drawn = 0, pu = 0; const uint64_t unf = g_xr.Unfinished(); const uint64_t frames = g_vrPairs - drawn; drawn = g_vrPairs;
    if (recs - seen > 60) Report("MOTION", seen);
    seen = recs;
    rlog::Write("MOTION fed %llu, missed ticks %llu | main thread busy %.1f ms, waiting %.1f ms | pictures due but unfinished %llu%s | %s", (unsigned long long)(fed - pf), (unsigned long long)(skippedTicks - ps), frames ? busyMs / frames : 0.0, frames ? waitMs / frames : 0.0, (unsigned long long)(unf - pu), g_xr.DoneCheck() ? " (held back)" : " (SHOWN)", g_xr.HoldText().c_str());
    pf = fed; ps = skippedTicks; pu = unf; busyMs = waitMs = 0; (void)secs;
}
}
