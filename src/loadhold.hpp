// LOADHOLD (2026-12-26, JJ: loading screen, black, loading screen, half-built world, loading screen, game). From the first loading screen until the
// world is really there the headset sees ONE thing: the loading screen. This is the decision only (tools/test_loadhold.cpp tests it); loadhold_live.hpp reads the game.
#pragma once
namespace ld {
enum Show { kGame = 0, kLoading = 1, kHold = 2 };   // the game's picture / its loading screen, flat and whole / the last loading picture again
struct In {
    bool known = false;      // the game's own loading state could be read
    bool up = false;         // a loading screen is on
    bool world = false;      // on the way into a world, or in one (not the start-up or the main menu)
    bool arrived = false;    // in the world, nobody is being moved, no further loading screen asked for
    bool open = false;       // the game's black fade is completely gone
    bool streaming = false;  // parts of the world still arriving
    double ms = 0;
};
constexpr double kSettle = 400, kStreamMax = 2500, kGiveUp = 8000;
struct Hold {
    bool held = false; double hidden = -1, ok = -1; const char* why = "";
    Show Step(const In& i, bool on) {
        if (!on || !i.known) { held = false; why = "off or not readable"; return kGame; }
        if (i.up) { held = i.world; hidden = ok = -1; return kLoading; }
        if (!held) return kGame;
        if (hidden < 0) hidden = i.ms;
        if (!i.arrived || !i.open) ok = -1; else if (ok < 0) ok = i.ms;
        if (!i.world) why = "back to the main menu";
        else if (ok >= 0 && i.ms - ok >= kSettle && !i.streaming) why = "world ready";
        else if (ok >= 0 && i.ms - ok >= kStreamMax) why = "world ready, parts still arriving";
        else if (i.ms - hidden >= kGiveUp) why = "waited long enough";
        else return kHold;
        held = false; return kGame;
    }
};
}
