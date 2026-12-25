#pragma once
// No Rest for the Wicked VR panel look - "Isola Sacra by candlelight" (built on the shared vr_panel_kit.hpp).
// Mood taken from the game's painterly dark-fantasy art direction: a storm-bruised dusk sky over the Isle, sea cliffs
// and the spires of Sacrament as a dark silhouette, slanting rain, drifting ember motes, brush-stroke texture, and a
// gilded frame with filigree corners like an old illuminated page. Warm umber blacks, parchment text, aged gold,
// and the crimson of the game's Pestilence accents.
// 100% original procedural ImDrawList artwork - no game assets, logos or fonts.
#include "vr_panel_kit.hpp"

namespace nrtw::panel_look {
using namespace vrpanel;

// Crimson is not one of the kit's slots: keep it local.
inline ImU32 crimson(int a) { return rgba(168, 38, 32, a); }

// Gothic arch window (for the town silhouette): rectangle + pointed top
inline void arch_window(ImDrawList* dl, float x, float y, float w, float h, ImU32 c) {
    dl->AddRectFilled(ImVec2(x, y + w * 0.6f), ImVec2(x + w, y + h), c);
    const ImVec2 tri[3] = { ImVec2(x, y + w * 0.62f), ImVec2(x + w * 0.5f, y), ImVec2(x + w, y + w * 0.62f) };
    dl->AddTriangleFilled(tri[0], tri[1], tri[2], c);
}

// Filigree corner: a curled gilt flourish made of arcs and a small diamond
inline void filigree(ImDrawList* dl, ImVec2 o, float sx, float sy, ImU32 c, ImU32 cSoft) {
    auto P = [&](float x, float y) { return ImVec2(o.x + x * sx, o.y + y * sy); };
    dl->AddLine(P(0, 92), P(0, 18), c, 2.0f);
    dl->AddLine(P(18, 0), P(92, 0), c, 2.0f);
    dl->AddBezierCubic(P(0, 18), P(0, 6), P(6, 0), P(18, 0), c, 2.0f, 16);
    // inner curl
    dl->AddBezierCubic(P(10, 64), P(10, 26), P(26, 10), P(64, 10), cSoft, 1.4f, 24);
    dl->AddBezierCubic(P(24, 40), P(22, 26), P(30, 22), P(40, 24), cSoft, 1.2f, 16);
    dl->AddCircle(P(40, 24), 3.2f, cSoft, 12, 1.2f);
    dl->AddCircle(P(24, 40), 3.2f, cSoft, 12, 1.2f);
    // corner jewel
    const ImVec2 d[4] = { P(14, 6), P(22, 14), P(14, 22), P(6, 14) };
    dl->AddConvexPolyFilled(d, 4, c);
    // tapering leaf ticks along both edges
    for (int k = 0; k < 3; ++k) {
        const float t = 100.0f + k * 14.0f;
        dl->AddLine(P(0, t), P(0, t + 6), cSoft, 1.4f);
        dl->AddLine(P(t, 0), P(t + 6, 0), cSoft, 1.4f);
    }
}

inline void nrtw_backdrop(ImDrawList* dl, ImVec2 p, ImVec2 s, double t) {
    const float horizon = p.y + s.y * 0.70f;

    // 1. Storm-bruised dusk: a low ember-orange glow on the horizon, a cold slate glow high left (1-alpha rings = no banding)
    const ImVec2 sunC(p.x + s.x * 0.70f, horizon - 18.0f);
    for (int k = 0; k < 44; ++k) dl->AddCircleFilled(sunC, s.x * 0.50f * (1.0f - k / 48.0f), col(kGold, 1), 96);
    for (int k = 0; k < 20; ++k) dl->AddCircleFilled(sunC, s.x * 0.16f * (1.0f - k / 24.0f), crimson(1), 64);
    const ImVec2 coldC(p.x + s.x * 0.16f, p.y + s.y * 0.10f);
    for (int k = 0; k < 28; ++k) dl->AddCircleFilled(coldC, s.x * 0.36f * (1.0f - k / 32.0f), col(kHair, 1), 80);

    // 2. Painterly cloud bands: long soft brush strokes drifting slowly
    for (uint32_t i = 0; i < 26; ++i) {
        const float u = hash01(i * 7 + 1), v = hash01(i * 7 + 2), w = hash01(i * 7 + 3);
        const float y = p.y + s.y * (0.06f + 0.52f * v * v);
        const float len = s.x * (0.18f + 0.30f * w);
        const float x = p.x + float(std::fmod(double(u) * (s.x + len) + t * (4.0 + 6.0 * w), double(s.x + len))) - len;
        const float th = 5.0f + 12.0f * w;
        const bool warm = y > p.y + s.y * 0.40f;
        const int a = int(10 + 14 * w);
        dl->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(x + len, y + th),
                                    warm ? col(kGold, 0) : col(kHair, 0), warm ? col(kGold, a) : col(kHair, a),
                                    warm ? col(kGold, a / 2) : col(kHair, a / 2), warm ? col(kGold, 0) : col(kHair, 0));
    }

    // 3. Sea below the horizon, with a broken ember reflection under the glow
    dl->AddRectFilledMultiColor(ImVec2(p.x, horizon), ImVec2(p.x + s.x, p.y + s.y),
                                rgba(22, 17, 14, 235), rgba(22, 17, 14, 235), rgba(9, 7, 6, 252), rgba(9, 7, 6, 252));
    for (uint32_t i = 0; i < 54; ++i) {
        const float v = hash01(i * 13 + 4), w = hash01(i * 13 + 5);
        const float y = horizon + 6.0f + v * v * (p.y + s.y - horizon - 12.0f);
        const float rw = (18.0f + 80.0f * w) * (1.0f - v * 0.6f);
        const float rx = sunC.x + (hash01(i * 13 + 6) - 0.5f) * (60.0f + 260.0f * v) + std::sin(float(t) * 0.7f + i) * 5.0f;
        const int a = int((18 + 40 * (1.0f - v)) * (0.7f + 0.3f * std::sin(float(t) * 1.3f + i * 2.3f)));
        dl->AddRectFilled(ImVec2(rx - rw * 0.5f, y), ImVec2(rx + rw * 0.5f, y + 1.6f), col(kGold, a));
    }

    // 4. Sea cliffs (left) rising to the walled town with its cathedral spires (right of centre)
    const ImU32 ink = rgba(12, 9, 8, 250);
    {
        ImVec2 cliff[9] = {
            ImVec2(p.x - 10, horizon + 40), ImVec2(p.x - 10, horizon - 150), ImVec2(p.x + s.x * 0.06f, horizon - 175),
            ImVec2(p.x + s.x * 0.13f, horizon - 120), ImVec2(p.x + s.x * 0.19f, horizon - 132), ImVec2(p.x + s.x * 0.26f, horizon - 60),
            ImVec2(p.x + s.x * 0.33f, horizon - 38), ImVec2(p.x + s.x * 0.40f, horizon - 8), ImVec2(p.x + s.x * 0.40f, horizon + 40) };
        // fan from a point inside so the outline may be concave
        const ImVec2 hub(p.x + s.x * 0.12f, horizon + 20);
        for (int k = 0; k < 8; ++k) dl->AddTriangleFilled(hub, cliff[k], cliff[k + 1], ink);
        for (int k = 1; k < 7; ++k) dl->AddLine(cliff[k], cliff[k + 1], col(kGold, 40), 1.2f); // rim light from the dusk
    }
    float x = p.x + s.x * 0.36f;
    for (int i = 0; x < p.x + s.x * 0.98f; ++i) {
        const float r0 = hash01(i * 23 + 9), r1 = hash01(i * 23 + 10);
        const float w = 26.0f + 46.0f * r0;
        const float h = 34.0f + 90.0f * r1;
        const float top = horizon - h;
        dl->AddRectFilled(ImVec2(x, top), ImVec2(x + w, horizon + 4), ink);
        // pitched roofs, or a tall spire every few houses
        if (i % 5 == 2) {
            const float sw = w * 0.55f, sx = x + (w - sw) * 0.5f, sh = 150.0f + 80.0f * r0;
            dl->AddRectFilled(ImVec2(sx, top - sh * 0.45f), ImVec2(sx + sw, top), ink);
            dl->AddTriangleFilled(ImVec2(sx - 2, top - sh * 0.45f), ImVec2(sx + sw * 0.5f, top - sh), ImVec2(sx + sw + 2, top - sh * 0.45f), ink);
            dl->AddLine(ImVec2(sx + sw * 0.5f, top - sh), ImVec2(sx + sw * 0.5f, top - sh - 16), ink, 2.0f);
            dl->AddLine(ImVec2(sx + sw * 0.5f - 5, top - sh - 10), ImVec2(sx + sw * 0.5f + 5, top - sh - 10), ink, 2.0f);
            arch_window(dl, sx + sw * 0.32f, top - sh * 0.40f, sw * 0.36f, sh * 0.22f,
                        col(kGold, int(70 + 60 * (0.5f + 0.5f * std::sin(float(t) * 1.7f + i)))));
        } else {
            dl->AddTriangleFilled(ImVec2(x - 3, top), ImVec2(x + w * 0.5f, top - w * 0.55f), ImVec2(x + w + 3, top), ink);
        }
        // candle-lit windows, flickering
        for (float wy = top + 10.0f; wy < horizon - 10.0f; wy += 16.0f)
            for (float wx = x + 6.0f; wx < x + w - 8.0f; wx += 12.0f) {
                const float wh = hash01(uint32_t(wx * 7 + wy * 13 + i * 29));
                if (wh > 0.84f) {
                    const int a = int((60 + 90 * wh) * (0.75f + 0.25f * std::sin(float(t) * (2.0f + 3.0f * wh) + wx)));
                    arch_window(dl, wx, wy, 5.0f, 8.0f, col(kGold, a));
                }
            }
        x += w + 2.0f;
    }
    dl->AddLine(ImVec2(p.x, horizon), ImVec2(p.x + s.x, horizon), col(kGold, 60), 1.0f);

    // 5. Slanting rain and drifting embers (warm motes rising from the town)
    for (uint32_t i = 0; i < 140; ++i) {
        const float u = hash01(i * 5 + 21), v = hash01(i * 5 + 22), w = hash01(i * 5 + 23);
        const float len = 12.0f + 22.0f * w, sp = 220.0f + 300.0f * w;
        const float y = p.y + float(std::fmod(double(v) * s.y + t * sp, double(s.y)));
        const float rx = p.x + float(std::fmod(double(u) * s.x - (y - p.y) * 0.22, double(s.x) + 1.0)) ;
        dl->AddLine(ImVec2(rx, y), ImVec2(rx - len * 0.22f, y + len), col(kHair, int(8 + 16 * w)), 1.0f);
    }
    for (uint32_t i = 0; i < 46; ++i) {
        const float u = hash01(i * 11 + 31), v = hash01(i * 11 + 32), w = hash01(i * 11 + 33);
        const float span = s.y * 0.62f;
        const float y = horizon - float(std::fmod(double(v) * span + t * (10.0 + 16.0 * w), double(span)));
        const float ex = p.x + s.x * (0.36f + 0.60f * u) + std::sin(float(t) * 0.8f + i * 1.7f) * 18.0f;
        const float fade = (y - (horizon - span)) / span;
        const int a = int(30 + 120 * w * (fade > 0.0f ? fade : 0.0f));
        dl->AddCircleFilled(ImVec2(ex, y), 1.4f + 1.6f * w, (i % 4 == 0) ? crimson(a) : col(kGold, a), 8);
    }

    // 6. Fine canvas / brush texture: faint diagonal strokes so flat areas read as painted, not digital
    for (uint32_t i = 0; i < 90; ++i) {
        const float u = hash01(i * 3 + 41), v = hash01(i * 3 + 42), w = hash01(i * 3 + 43);
        const ImVec2 a0(p.x + u * s.x, p.y + v * s.y);
        dl->AddLine(a0, ImVec2(a0.x + 40.0f + 60.0f * w, a0.y - 10.0f - 14.0f * w), rgba(255, 236, 200, 4), 3.0f);
    }

    // 7. Gilded frame: double hairline, filigree corners, and a small crimson seal at the top centre
    const float m = 14.0f;
    const ImVec2 a(p.x + m, p.y + m), b(p.x + s.x - m, p.y + s.y - m);
    dl->AddRect(ImVec2(a.x + 6, a.y + 6), ImVec2(b.x - 6, b.y - 6), col(kGold, 60), 0.0f, 0, 1.0f);
    const ImU32 gold = col(kGold, 225), goldSoft = col(kGold, 140);
    filigree(dl, a, 1.0f, 1.0f, gold, goldSoft);
    filigree(dl, ImVec2(b.x, a.y), -1.0f, 1.0f, gold, goldSoft);
    filigree(dl, ImVec2(a.x, b.y), 1.0f, -1.0f, gold, goldSoft);
    filigree(dl, b, -1.0f, -1.0f, gold, goldSoft);
    const ImVec2 seal(p.x + s.x * 0.5f, a.y + 6);
    dl->AddCircleFilled(seal, 9.0f, crimson(220), 20);
    dl->AddCircle(seal, 12.0f, gold, 24, 1.4f);
    dl->AddLine(ImVec2(seal.x - 120, seal.y), ImVec2(seal.x - 16, seal.y), goldSoft, 1.2f);
    dl->AddLine(ImVec2(seal.x + 16, seal.y), ImVec2(seal.x + 120, seal.y), goldSoft, 1.2f);

    // 8. Pointed-arch tab over the content card (echoes the town's windows)
    const float cx0 = p.x + kMargin + kNavW + kGap, cy0 = p.y + kHeadH + 6.0f;
    dl->AddTriangleFilled(ImVec2(cx0, cy0), ImVec2(cx0 + 22.0f, cy0 - 12.0f), ImVec2(cx0 + 44.0f, cy0), gold);
    dl->AddLine(ImVec2(cx0 + 52.0f, cy0 - 1.0f), ImVec2(cx0 + 220.0f, cy0 - 1.0f), goldSoft, 1.4f);
}

// Watermark in the open left rail: a compass-rose sigil inside a thorn ring (an old sea chart of the Isle)
inline void nrtw_watermark(ImDrawList* dl, ImVec2 c, float r, int a) {
    dl->AddCircle(c, r, col(kGold, a), 96, 1.8f);
    dl->AddCircle(c, r * 0.90f, col(kGold, a * 2 / 3), 96, 1.0f);
    dl->AddCircle(c, r * 0.30f, col(kGold, a), 48, 1.4f);
    // thorn ring between the two outer circles
    for (int i = 0; i < 36; ++i) {
        const float ang = i * (6.2831853f / 36.0f);
        const ImVec2 d(std::cos(ang), std::sin(ang)), n(-d.y, d.x);
        const ImVec2 base(c.x + d.x * r * 0.90f, c.y + d.y * r * 0.90f);
        dl->AddTriangleFilled(ImVec2(base.x + n.x * 3.0f, base.y + n.y * 3.0f), ImVec2(base.x - n.x * 3.0f, base.y - n.y * 3.0f),
                              ImVec2(c.x + d.x * r * 0.985f, c.y + d.y * r * 0.985f), col(kGold, a / 2));
    }
    // eight-point compass rose: long cardinal points, short diagonals, one half of each point filled
    for (int k = 0; k < 8; ++k) {
        const float ang = -1.5707963f + k * 0.7853982f;
        const float len = (k % 2 == 0) ? r * 0.82f : r * 0.50f, wd = (k % 2 == 0) ? r * 0.11f : r * 0.07f;
        const ImVec2 d(std::cos(ang), std::sin(ang)), n(-d.y, d.x);
        const ImVec2 tip(c.x + d.x * len, c.y + d.y * len);
        const ImVec2 l(c.x + n.x * wd, c.y + n.y * wd), rr(c.x - n.x * wd, c.y - n.y * wd);
        dl->AddTriangleFilled(c, tip, l, (k == 0) ? crimson(a * 3) : col(kGold, a));
        dl->AddTriangle(c, tip, rr, col(kGold, a), 1.0f);
    }
    dl->AddCircleFilled(c, r * 0.06f, col(kGold, a * 2), 16);
}

// Selection: warm candle-gold wash fading right, gilt left bar with a small crimson gem, thin gilt underline
inline void nrtw_select(ImDrawList* dl, ImVec2 a, ImVec2 b, float k) {
    dl->AddRectFilledMultiColor(a, b, col(kGold, int(96 * k)), col(kGoldDk, int(18 * k)), col(kGoldDk, int(18 * k)), col(kGold, int(96 * k)));
    dl->AddRectFilled(a, ImVec2(a.x + 4.0f, b.y), col(kGold, int(255 * k)));
    const float cy = (a.y + b.y) * 0.5f;
    const ImVec2 gem[4] = { ImVec2(a.x + 2.0f, cy - 7.0f), ImVec2(a.x + 9.0f, cy), ImVec2(a.x + 2.0f, cy + 7.0f), ImVec2(a.x - 5.0f, cy) };
    dl->AddConvexPolyFilled(gem, 4, crimson(int(235 * k)));
    dl->AddPolyline(gem, 4, col(kGold, int(240 * k)), ImDrawFlags_Closed, 1.2f);
    dl->AddLine(ImVec2(a.x, b.y), ImVec2(b.x, b.y), col(kGold, int(170 * k)), k > 0.7f ? 1.6f : 1.1f);
    dl->AddLine(ImVec2(a.x, a.y), ImVec2(a.x + (b.x - a.x) * 0.35f, a.y), col(kGold, int(90 * k)), 1.0f);
}

inline void style(ImGuiIO& io, bool (*stepF)(const char*, float*, float, float, const char*),
                  bool (*stepI)(const char*, int*, int, int, const char*)) {
    Look& l = L();
    const int bgTop[3]{14, 11, 10};      // warm umber black
    const int bgLow[3]{28, 21, 17};
    const int card[3]{15, 12, 10};
    const int text[3]{238, 226, 202};    // parchment
    const int dim[3]{168, 152, 128};
    const int hair[3]{150, 136, 118};    // weathered pewter
    const int gold[3]{208, 164, 86};     // aged gold
    const int goldDk[3]{120, 82, 36};
    const int glow[3]{186, 64, 48};      // pestilence crimson (kit uses it for small glows)
    for (int i = 0; i < 3; ++i) {
        l.bgTop[i] = bgTop[i]; l.bgLow[i] = bgLow[i]; l.card[i] = card[i]; l.text[i] = text[i]; l.dim[i] = dim[i];
        l.hair[i] = hair[i]; l.accent[i] = gold[i]; l.accentDk[i] = goldDk[i]; l.glow[i] = glow[i];
    }
    l.faceFile    = "C:\\Windows\\Fonts\\segoeui.ttf";   // clean body text, sharp in the headset (PANELLOOK)
    l.displayFile = "C:\\Windows\\Fonts\\palab.ttf";     // Palatino Linotype Bold for titles: old-book serif
    l.titleTrack  = 5.0f;
    l.labelTrack  = 4.0f;
    l.navTrack    = 3.0f;
    l.corner      = 0.0f;   // the gilded filigree frame is drawn in nrtw_backdrop
    l.cardAlpha   = 214;
    l.backdrop    = &nrtw_backdrop;
    l.watermark   = &nrtw_watermark;
    l.select      = &nrtw_select;
    l.stepF       = stepF;
    l.stepI       = stepI;
    l.closeHint   = "HOLD BOTH STICKS  CLOSE";
    l.navNumbers  = false;  // section captions carry roman numerals instead
    vrpanel::apply(io);
}

} // namespace nrtw::panel_look
