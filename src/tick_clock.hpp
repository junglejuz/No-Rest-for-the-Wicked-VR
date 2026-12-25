#pragma once
// The headset's refreshes, counted. Normally xrWaitFrame reports each one. With `RepeatPictures=0` (JJ 2026-12-25: Virtual Desktop must show the real
// rate) nothing is sent on a refresh that has no new game picture, so there is no xrWaitFrame for it either: Skip() counts it from the clock instead.
// The game starts its pictures on these ticks, so they must go on or it would wait for a frame that never comes.
#include <cmath>
#include <cstdint>
struct TickClock {
    uint64_t no = 0; int64_t shownNs = 0; double sec = 0; bool skipped = false;   // tick number, when it is on the display, measured length
    double wokeMs = 0, leadMs = 0; bool haveLead = false;                         // clock time of this tick; earliest wake-up seen, relative to its display time
    double shortest = 0;
    // A runtime that thinks the game is slow may report 2 or 3 refreshes as one (VR_ESSENTIALS 11 SVRPACE). Following that would halve the game.
    float Period(float ms) {
        if (!(ms > 4.0f && ms < 60.0f)) return 0;
        if (shortest <= 0 || ms < shortest) shortest = ms;
        const double r = ms / shortest; const int k = (int)(r + 0.5);
        if (k >= 2 && k <= 3 && fabs(r - k) < 0.1) return (float)shortest;
        shortest = ms; return ms;
    }
    void Real(int64_t predictedNs, double nominal, double nowMs) {   // xrWaitFrame came back
        const double d = shownNs ? (predictedNs - shownNs) / 1e9 : nominal; int n = (int)floor(d / nominal + 0.5);
        if (sec < nominal * 0.9 || sec > nominal * 1.1) sec = nominal;
        if (n < 1 && !skipped) n = 1;
        if (!skipped && n <= 4 && fabs(d / n - nominal) < nominal * 0.1) sec += (d / n - sec) * 0.01;
        // after skipped refreshes the report may name one we already counted: keep the count, take over its exact time
        if (n < 1) shownNs = predictedNs - (int64_t)llround(n * nominal * 1e9); else { no += n; shownNs = predictedNs; }
        const double l = nowMs - shownNs / 1e6; leadMs = haveLead && l > leadMs + 0.02 ? leadMs + 0.02 : l; haveLead = true;
        wokeMs = nowMs; const double due = shownNs / 1e6 + leadMs; if (due < nowMs && due > nowMs - sec * 1000) wokeMs = due;
        skipped = false;
    }
    double NextMs() const { return wokeMs + sec * 1000; }
    void Skip() { no++; shownNs += (int64_t)llround(sec * 1e9); wokeMs = NextMs(); skipped = true; }
};
