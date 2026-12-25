// Offline check of three pieces, copied from the source by the step that wrote this file: PickSlot (xr_host.cpp), the tick choice of
// WaitTick (same rule, written out below) and SimClock (smooth.hpp). A game with hitches runs against a 90 Hz headset.
#include <cstdlib>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <random>
#include <vector>
#include <algorithm>
constexpr int kMaxHold = 7, kRingSlots = 10; struct Pose { uint64_t tick = 0; }; struct RingSlot { Pose pose; uint64_t seq = 0; bool valid = false; double done = 0; };
struct X { RingSlot ring[kRingSlots]; int ringWriteIdx = 0, ringLatestIdx = -1; uint64_t ringWriteSeq = 0, tickNo = 0; double now = 0; bool Done(const RingSlot& q) const { return q.done <= now; }
    std::atomic<int> holdWant{-1}, holdNow{2}; int ageN = 0, ages[kMaxHold + 1] = {}, calm = 0; uint64_t agedSeq = 0; std::atomic<uint64_t> onTime{0}, lateShown{0};
    int shownIdx = -1; uint64_t shownSeq = 0;
    // DONE CHECK (2026-12-24). The game and the headset side use two graphics devices, and nothing orders their work: a slot was offered as soon as the
    // copy into it was ASKED for. When the graphics card ran late the headset got what the slot held before, a picture from ~5 pictures ago, so the
    // world jumped back and forth exactly when the game could not keep up (tools/test_handover.cpp). Now a slot counts only once its copy has finished.
    std::atomic<bool> askDone{true}; std::atomic<uint64_t> unfinished{0};
    int PickSlot() {   // ringMtx held
        uint64_t seen = agedSeq;
        for (int i = 0; i < kRingSlots; i++) {
            const RingSlot& q = ring[i]; if (!q.valid || q.seq <= agedSeq || !Done(q)) continue;   // a pair arrives when the graphics card has finished it
            const uint64_t age = tickNo > q.pose.tick ? tickNo - q.pose.tick : 0; ageN++; ages[age < 1 ? 0 : age > kMaxHold ? kMaxHold : (int)age]++; if (q.seq > seen) seen = q.seq;
        }
        agedSeq = seen;
        if (ageN >= 180) {   // the shortest delay that at most 1 pair in 60 would miss: longer at once, shorter only after a calm while
            int want = 1, ok = ages[0] + ages[1]; while (want < kMaxHold && (ageN - ok) * 60 > ageN) ok += ages[++want];
            if (want > holdNow.load()) { holdNow.store(want); calm = 0; }
            else if (want < holdNow.load()) { if (++calm >= 6) { holdNow.store(holdNow.load() - 1); calm = 0; } } else calm = 0;
            ageN = 0; for (int& a : ages) a = 0;
        }
        const int h = holdWant.load() < 0 ? holdNow.load() : holdWant.load();
        if (ringLatestIdx < 0 || !ring[ringLatestIdx].valid) return -1;
        // `old` = what the pick would be without asking the graphics card; counted whenever that one was not finished yet
        const auto choose = [&](bool ask) { int b = -1; for (int i = 0; i < kRingSlots; i++) if (ring[i].valid && (!ask || Done(ring[i])) && ring[i].pose.tick + h <= tickNo && (b < 0 || ring[i].seq > ring[b].seq)) b = i; return b; };
        const int old = h == 0 ? ringLatestIdx : choose(false); if (old >= 0 && !Done(ring[old])) unfinished.fetch_add(1);
        const bool ask = askDone.load(); int best = ask ? choose(true) : old;
        const bool haveShown = shownIdx >= 0 && ring[shownIdx].valid && ring[shownIdx].seq == shownSeq;
        if (best < 0 || (haveShown && ring[best].seq < shownSeq)) {
            best = haveShown ? shownIdx : ask ? -1 : ringLatestIdx;
            if (best < 0) for (int i = 0; i < kRingSlots; i++) if (ring[i].valid && Done(ring[i]) && (best < 0 || ring[i].seq > ring[best].seq)) best = i;
            if (best < 0) return -1;   // the very first pair is still being drawn
        }
        if (ring[best].seq != shownSeq) (tickNo - ring[best].pose.tick == (uint64_t)h ? onTime : lateShown).fetch_add(1);
        shownIdx = best; shownSeq = ring[best].seq; return best;
    }
};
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

static int bad = 0;
// work = ms per game frame, hitch = share of frames that take 8..30 ms longer; gpu = ms from the end of a frame to its pair
static void Run(const char* name, double work, double hitch, double gpu, int step, int cushion, int hold, double limit, double gpuBusy = 0) {
    const double P = 1000.0 / 90; std::mt19937 r(7); std::normal_distribution<double> g(0, 0.8); std::uniform_real_distribution<double> u(0, 1);
    X x; x.holdWant = hold; uint64_t used = 0; double now = 0; struct A { double at, done; uint64_t tick; }; std::vector<A> q; size_t qi = 0; int skips = 0, frames = 0; double lastAt = 0;
    const uint64_t T = 9000;
    while (now < T * P) {   // the game
        now = std::max(now, (used + step) * P); const uint64_t latest = (uint64_t)(now / P + 1e-6), want = used + step, behind = latest - want;
        const uint64_t t = behind <= (uint64_t)cushion ? want : latest; if (t != want) skips++; used = t; frames++;
        now += std::max(3.0, work + g(r)) + (u(r) < hitch ? 8 + 22 * u(r) : 0); const double at = std::max(now + 0.5, q.empty() ? 0.0 : q.back().at + 0.1); lastAt = std::max(std::max(at + gpu, lastAt + 0.1), lastAt + gpuBusy); q.push_back({ at, lastAt, t });
    }
    int shown = 0, wrong = 0, rep = 0, back = 0, unf = 0; uint64_t lastT = 0, lastShow = 0;
    for (uint64_t t = 1; t < T; t++) {   // the headset
        x.now = t * P;
        while (qi < q.size() && q[qi].at <= t * P) { RingSlot& s = x.ring[x.ringWriteIdx]; s.pose.tick = q[qi].tick; s.seq = ++x.ringWriteSeq; s.valid = true; s.done = q[qi].done; x.ringLatestIdx = x.ringWriteIdx; x.ringWriteIdx = (x.ringWriteIdx + 1) % kRingSlots; qi++; }
        x.tickNo = t; const int i = x.PickSlot(); if (i < 0 || t < 2000) continue; if (!x.Done(x.ring[i])) unf++;
        const uint64_t st = x.ring[i].pose.tick; if (st < lastT) back++; if (st == lastT) rep++; else { shown++; if (lastT && st - lastT != t - lastShow) wrong++; lastT = st; lastShow = t; }
    }
    const double w = 100.0 * wrong / (shown ? shown : 1); const bool ok = !back && !unf && (limit < 0 || w <= limit); if (!ok) bad++;
    printf("%s %-42s delay %d: wrong step %5.1f %%, repeats %4.1f %%, game skipped %4.1f %%, backwards %d, unfinished shown %d\n", ok ? (limit < 0 ? "info" : "PASS") : "FAIL", name, hold < 0 ? x.holdNow.load() : hold, w, 100.0 * rep / (rep + shown), 100.0 * skips / frames, back, unf);
}
static void Clock(const char* name, double jump) {   // simulation frames arrive at 60 Hz, the game's own offset wobbles; ours must move by exactly dt
    SimClock c; std::mt19937 r(3); std::normal_distribution<double> g(0, 0.25); double t = 0, prev = 0, worst = 0, game = 0, pg = 0; const double dt = 1 / 90.0;
    for (int i = 0; i < 5000; i++) { t += dt; const double base = i > 2500 ? jump : 0, newest = floor(t * 60 + base), want = t * 60 - 2 + g(r) + base; const double o = c.Next(newest, newest - want, dt), s = newest - o;
        if (i > 10 && !(i >= 2500 && i < 2503)) { worst = std::max(worst, fabs(s - prev - dt * 60)); game = std::max(game, fabs(want - pg - dt * 60)); } prev = s; pg = want; }
    const bool ok = worst <= 0.02 * dt * 60 + 1e-9 && fabs(prev - (t * 60 - 2 + jump)) < 0.5; if (!ok) bad++;
    printf("%s clock, %-34s worst step error %.3f (game's own %.3f) simulation frames, end error %.2f, restarts %llu\n", ok ? "PASS" : "FAIL", name, worst, game, prev - (t * 60 - 2 + jump), (unsigned long long)c.snaps);
}
int main() {
    Run("steady game, new", 8.3, 0, 2, 1, 2, -1, 0.1);            Run("near the limit, new", 10.4, 0, 3, 1, 2, -1, 0.5);
    Run("1 % hitches, last build", 8.3, .01, 2, 1, 0, -1, -1);    Run("1 % hitches, new", 8.3, .01, 2, 1, 2, -1, 1.0);
    Run("4 % hitches, last build", 9.5, .04, 2, 1, 0, -1, -1);    Run("4 % hitches, new", 9.5, .04, 2, 1, 2, -1, 4.0);
    Run("4 % hitches, bigger cushion", 9.5, .04, 2, 1, 3, -1, 4.0); Run("too slow for 90, new", 12, .02, 2, 1, 2, -1, -1);
    Run("too slow for 90, half rate", 13, .04, 3, 2, 2, -1, 1.0); Run("old way (newest pair)", 9.5, .04, 2, 1, 0, 0, -1);
    Run("graphics card just too slow, half rate", 9.5, .02, 6, 2, 2, -1, 1.0, 13); Run("graphics card near its limit", 9.5, .01, 6, 1, 2, -1, 2.0, 10.5);
    Clock("wobbling game", 0); Clock("game jumps 1.5 frames", 1.5); Clock("game jumps 9 frames", 9);
    puts(bad ? "FAILED" : "ALL PASS"); return bad != 0;
}
