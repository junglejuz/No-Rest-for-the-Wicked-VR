// GAMEFX (2026-12-24): the game's own picture settings, changed for VR only. The game keeps them as plain fields of its MoonRenderPipelineAsset (its settings
// page writes the same fields: re/ xdis of PlayerSettingsDefaultBindings). We write the wanted value before each pair and remember the game's own one; "as the
// game" puts that back. Nothing goes into the player's saved settings. Live: `fx`, `upscale 0..4`, `blur|dof|refl|fog|bounce 0|1`, `shake 0..1`, `camdist 0.6..1.6`.
namespace fx {
struct Field { const char* name; int size; uint32_t base = 0, put = 0; int off = -1; bool held = false; };
static uint32_t Read(const uint8_t* p, int n) { uint32_t v = 0; memcpy(&v, p, n); return v; }
// want = hold value v; otherwise hand the game's own value back once. A different value than ours = the game changed it meanwhile: that is its new own value.
static void Hold(Field& f, uint8_t* o, bool want, uint32_t v) {
    if (f.off < 0) return;
    uint8_t* p = o + f.off; const uint32_t cur = Read(p, f.size);
    if (want) { if (!f.held || cur != f.put) f.base = cur; if (cur != v) memcpy(p, &v, f.size); f.put = v; f.held = true; }
    else if (f.held) { if (cur == f.put) memcpy(p, &f.base, f.size); f.held = false; }
}
}
