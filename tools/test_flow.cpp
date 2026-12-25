// Offline check of "any frame rate is fine" (JJ 2026-12-24: 80 is good, 70 is good): a graphics card too slow for 90 Hz, the real picture chooser
// (PickSlot, copied from xr_host.cpp), and a game that moves the world with the time step of the frame BEFORE (measured, H5 motion.csv).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <random>
#include <vector>
#include <algorithm>
#include "../src/tick_clock.hpp"
constexpr int kMaxHold = 7; constexpr int kRingSlots = 10; struct Pose { uint64_t tick = 0; }; struct RingSlot { Pose pose; uint64_t seq = 0; bool valid = false; double done = 0; };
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
struct Out { double fps = 0, uneven = 0, off = 0; int maxStep = 0, hold = 0; };
// cushion: ticks a late frame may lag before it skips; label: true = the picture is due at the moment it really shows (step of the frame before)
static Out Run(int cushion, bool label, double cpu, double gpu, double spread, int cap = 7) {
    const double T = 1000.0 / 90, secs = 60, from = 15; X x; std::mt19937 g(7); std::normal_distribution<double> nz(0, spread); if (cap < 7) x.holdWant = -1;
    uint64_t consumed = 0, seq = 0, frames = 0, shown = 0; double g1 = 0, g2 = 0, next = 0, content = 0, prevStep = 1; Out o; std::vector<double> made(1); std::vector<std::pair<uint64_t, double>> seen;
    for (uint64_t vs = 1; vs < (uint64_t)(secs * 90); vs++) {
        x.tickNo = vs; const double now = vs * T, end = now + T; x.now = now;
        const int p = x.PickSlot(); if (p >= 0 && x.ring[p].seq != shown) { shown = x.ring[p].seq; if (now > from * 1000) seen.push_back({ vs, made[shown] }); }
        for (;;) {
            const uint64_t want = consumed + 1; const double start = std::max({ next, g2, now }); if (start >= end || vs < want) break;
            const uint64_t tick = vs - want <= (uint64_t)cushion ? want : vs, n = tick - consumed, due = label && consumed ? consumed + 1 : tick;
            consumed = tick; content += prevStep; prevStep = (double)n;
            const double c = cpu * std::max(0.6, 1 + nz(g)), done = std::max(start + c, g1) + gpu * std::max(0.6, 1 + nz(g)); g2 = g1; g1 = done; next = start + c;
            auto& q = x.ring[x.ringWriteIdx]; q.pose.tick = due; q.seq = ++seq; q.valid = true; q.done = done; x.ringLatestIdx = x.ringWriteIdx; x.ringWriteIdx = (x.ringWriteIdx + 1) % kRingSlots; made.push_back(content);
            if (start > from * 1000) { frames++; o.maxStep = std::max(o.maxStep, (int)n); }
        }
    }
    double err = 0, sum = 0, mean = 0, var = 0; for (size_t i = 1; i < seen.size(); i++) { const double dv = (double)(seen[i].first - seen[i - 1].first); err += fabs((seen[i].second - seen[i - 1].second) / dv - 1) * dv; sum += dv; }
    for (auto& s : seen) mean += s.second - (double)s.first; mean /= seen.size(); for (auto& s : seen) var += pow(s.second - (double)s.first - mean, 2);
    o.fps = frames / (secs - from); o.uneven = 100 * err / sum; o.off = sqrt(var / seen.size()); o.hold = x.holdNow; return o;
}
// REPEAT PICTURES off (JJ 2026-12-25): the worker loop of xr_host.cpp (real TickClock, PickSlot above) against a modelled headset. The game may start a
// picture only when a tick is published. slow: a runtime that answers a missed refresh with half speed and reports two refreshes as one.
struct Sent { double made = 0, sent = 0, fresh = 0, uneven = 0, stall = 0; };
static Sent Loop(bool repeat, bool slow, double gpu, double spread, double pauseAt = -1) {
    const double T = 1000.0 / 90, secs = 60, from = 15000, end = secs * 1000; X x; TickClock c; std::mt19937 g(7); std::normal_distribution<double> nz(0, spread); std::uniform_real_distribution<double> wob(0, 0.6);
    uint64_t consumed = 0, seq = 0, last = 0, seqStart = 0; double t = 0, g1 = 0, g2 = 0, next = 0, content = 0, prevStep = 1, lastNew = 0, lastStart = 0; bool half = false; Sent o; std::vector<double> made(1); std::vector<std::pair<double, double>> seen; uint64_t frames = 0, fresh = 0;
    // the game runs from `a` to `b` with the ticks published so far
    const auto game = [&](double a, double b) {
        for (;;) {
            const uint64_t want = consumed + 1; const double start = std::max({ next, g2, a }); if (start >= b || c.no < want) return;
            if (pauseAt > 0 && start > pauseAt && start < pauseAt + 3000) return;   // a loading screen: no pictures for 3 s
            const uint64_t tick = c.no, n = tick - consumed, due = consumed ? consumed + 1 : tick; consumed = tick; content += prevStep; prevStep = (double)n;
            const double cpu = 6 * std::max(0.6, 1 + nz(g)), done = std::max(start + cpu, g1) + gpu * std::max(0.6, 1 + nz(g)); g2 = g1; g1 = done; next = start + cpu;
            if (start > from) { o.stall = std::max(o.stall, start - lastStart); if (!seqStart) seqStart = seq; } lastStart = start;
            auto& q = x.ring[x.ringWriteIdx]; q.pose.tick = due; q.seq = ++seq; q.valid = true; q.done = done; x.ringLatestIdx = x.ringWriteIdx; x.ringWriteIdx = (x.ringWriteIdx + 1) % kRingSlots; made.push_back(content);
        }
    };
    while (t < end) {
        double v = floor(t / T + 1e-6) + 1; if (slow && half && ((uint64_t)v & 1)) v += 1;
        const double back = v * T + wob(g); game(t, back); t = back;                    // xrWaitFrame
        const double nominal = c.Period((float)(slow && half ? 2 * T : T)) / 1000.0; c.Real((int64_t)((v + 2) * T * 1e6), nominal, t);
        const auto choose = [&] { x.tickNo = c.no; x.now = t; return x.PickSlot(); };
        int p = choose(); if (p >= 0 && x.ring[p].seq != last) lastNew = t; int skips = 0;
        while (!repeat && p >= 0 && x.ring[p].seq == last && t - lastNew < 250) {
            const double to = std::max(t, c.NextMs()); game(t, to); t = to; c.Skip(); skips++; p = choose(); if (x.ring[p].seq != last) lastNew = t;
        }
        half = skips > 0; if (p < 0) continue;
        const double sentAt = t + 1.0; game(t, sentAt); t = sentAt;
        if (t > from) { frames++; if (x.ring[p].seq != last) { fresh++; seen.push_back({ floor(t / T + 1e-6) + 1, made[x.ring[p].seq] }); } } last = x.ring[p].seq;
    }
    double err = 0, sum = 0; for (size_t i = 1; i < seen.size(); i++) { const double dv = seen[i].first - seen[i - 1].first; err += fabs(seen[i].second - seen[i - 1].second - dv); sum += dv; }
    const double s = (end - from) / 1000; o.made = (seq - seqStart) / s; o.sent = frames / s; o.fresh = fresh / s; o.uneven = 100 * err / sum; return o;
}
static bool Repeats() {
    bool ok = true; printf("\nREPEAT PICTURES  card ms +- | on: made/s sent/s uneven | off: made/s sent/s uneven | off, headset that halves: made/s sent/s longest stall\n");
    for (double sp : { 0.05, 0.12 }) for (double G : { 8.0, 12.5, 14.0, 16.0, 18.0, 21.0, 30.0 }) {
        const Sent a = Loop(true, false, G, sp), b = Loop(false, false, G, sp), h = Loop(false, true, G, sp);
        printf("%5.1f %2.0f %% | %5.1f %5.1f %4.1f %% | %5.1f %5.1f %4.1f %% | %5.1f %5.1f %4.0f ms", G, sp * 100, a.made, a.sent, a.uneven, b.made, b.sent, b.uneven, h.made, h.sent, h.stall);
        // the count must be the real one, the game must not lose speed, motion must stay as even as with repeats
        const bool good = a.sent > 89 && fabs(b.sent - b.made) < 1 && b.made > a.made - 1 && b.uneven < a.uneven + 2 && h.stall < 100; puts(good ? "  PASS" : "  FAIL"); ok &= good;
    }
    const Sent l = Loop(false, false, 16, 0.05, 30000), lo = Loop(true, false, 16, 0.05, 30000); printf("loading for 3 s: %.1f new pictures/s, %.1f sent/s, uneven %.1f %% (with repeats %.1f new, %.1f %%)", l.fresh, l.sent, l.uneven, lo.fresh, lo.uneven);
    const bool good = l.sent - l.fresh > 4 && l.sent - l.fresh < 7 && l.uneven < lo.uneven + 1 && l.fresh > lo.fresh - 0.5; puts(good ? "  PASS (the last picture is sent again meanwhile)" : "  FAIL"); return ok && good;
}
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0); bool ok = true;
    printf("uneven = speed error on screen, off = how far the world is from where it should be (headset ticks)\ncard ms +-   | before: pics/s uneven  off step | newest tick only          | newest tick + right moment (hold)\n");
    for (double sp : { 0.05, 0.12 }) for (double G : { 8.0, 11.5, 12.5, 14.0, 16.0, 18.0, 21.0 }) {
        const Out a = Run(2, false, 6, G, sp), b = Run(0, false, 6, G, sp), c = Run(0, true, 6, G, sp);
        printf("%5.1f %2.0f %% | %5.1f %5.1f %% %.2f %d | %5.1f %5.1f %% %.2f %d | %5.1f %5.1f %% %.2f %d (%d)", G, sp * 100, a.fps, a.uneven, a.off, a.maxStep, b.fps, b.uneven, b.off, b.maxStep, c.fps, c.uneven, c.off, c.maxStep, c.hold);
        const bool good = c.uneven < 5 && c.fps > a.fps - 1.5; puts(good ? "  PASS" : "  FAIL"); ok &= good; if (G > 12 && a.uneven < 20) { puts("  FAIL the old fault does not show here"); ok = false; }
    }
    ok &= Repeats();
    puts(ok ? "ALL PASS" : "FAILED"); return ok ? 0 : 1;
}
