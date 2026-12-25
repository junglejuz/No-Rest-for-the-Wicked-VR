// Offline: what the headset would be shown for the loads the game can produce (src/loadhold.hpp).
#include <cstdio>
#include <vector>
#include "../src/loadhold.hpp"
using namespace ld;
struct Part { double ms; bool up, world, arrived, open, streaming; };
static int bad = 0;
static void Run(const char* name, const std::vector<Part>& p, const char* want, double heldMin, double heldMax, bool on = true, bool known = true) {
    Hold h; double t = 1000, held = 0; char got[64] = {}; int n = 0; const char* c = "GLH";
    for (auto& x : p) for (double e = t + x.ms; t < e; t += 11) { In i{ known, x.up, x.world, x.arrived, x.open, x.streaming, t }; const Show s = h.Step(i, on); if (s == kHold) held += 11; if (!n || got[n - 1] != c[s]) if (n < 60) got[n++] = c[s]; }
    bool ok = held >= heldMin && held <= heldMax; const char *a = got, *b = want; while (*a && *a == *b) a++, b++; ok = ok && !*a && !*b; if (!ok) bad++;
    printf("%-58s shown %-8s held %5.0f ms  %s\n", name, got, held, ok ? "ok" : "WRONG");
}
int main() {
    //                                       ms    up world arrived open streaming
    Run("menu, load, black, fade in, play", { {500,0,0,0,1,0}, {5000,1,1,0,0,1}, {250,0,1,1,0,0}, {500,0,1,1,1,0}, {3000,0,1,1,1,0} }, "GLHG", 600, 700);
    Run("JJ: load, gap, load, world shows, load, play", { {500,0,0,0,1,0}, {5000,1,1,0,0,1}, {250,0,1,0,0,0}, {400,1,1,0,0,1}, {300,0,1,1,1,1}, {500,1,1,0,0,1}, {250,0,1,1,0,0}, {3000,0,1,1,1,0} }, "GLHLHLHG", 1100, 1300);
    Run("parts keep arriving for ever", { {2000,1,1,0,0,1}, {9000,0,1,1,1,1} }, "LHG", 2450, 2550);
    Run("the black never goes (film start)", { {2000,1,1,0,0,1}, {12000,0,1,1,0,0} }, "LHG", 7950, 8050);
    Run("start-up to the main menu: never held", { {3000,1,0,0,0,0}, {2000,0,0,0,0,0} }, "LG", 0, 0);
    Run("load broken off, back to the menu", { {2000,1,1,0,0,1}, {200,0,1,0,0,0}, {2000,0,0,0,1,0} }, "LHG", 150, 250);
    Run("travel inside the world", { {1000,0,1,1,1,0}, {500,0,1,0,0,0}, {3000,1,1,0,0,1}, {100,0,1,0,0,0}, {2000,0,1,1,1,0} }, "GLHG", 480, 550);
    Run("ordinary fade in play (no loading screen): untouched", { {1000,0,1,1,1,0}, {1000,0,1,1,0,1}, {1000,0,1,1,1,0} }, "G", 0, 0);
    Run("switched off", { {2000,1,1,0,0,1}, {2000,0,1,1,0,0} }, "G", 0, 0, false);
    Run("game state not readable", { {2000,1,1,0,0,1}, {2000,0,1,1,0,0} }, "G", 0, 0, true, false);
    printf(bad ? "%d WRONG\n" : "ALL OK\n", bad); return bad;
}
