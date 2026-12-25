#pragma once
// vrcore Stereo Rebuild "recon" - one eye drawn per frame, the other rebuilt from its picture + depth + its own last real frame.
// From AKN (akvr_native/src/recon.cpp, GOTGVR-derived, GPL-3.0); see recon.cpp's header. D3D11 immediate context.
// Matrices: 16 floats, row-vector (v * M) D3D convention, view with translation; any world unit (`recon unitm` = units per metre).
// Depth: standard (ndc z = d) by default; `recon depthrev 1` for reversed (ndc z = 1 - d) - give the lens as the matching
// standard projection (ndc z = P10/P11 + P14 / w).
#include <d3d11.h>

bool vrc_recon_on();                 // stereo=recon / `recon 1`
bool vrc_recon_post_on();            // 1 = rebuild AFTER DLSS (the drawn eye's DLSS output, headset size)
int  vrc_recon_post();
int  vrc_recon_preset();             // 0 Custom, 1 Best picture, 2 Balanced, 3 Fastest
int  vrc_recon_det();
void vrc_recon_set(int on);
void vrc_recon_why(const char* why); // why the rebuild is not running (logged once per change)
// NrtwVR copy of vrcore's file: object motion on D3D11 (R16G16_FLOAT, depth size, uv per frame), set before each build; the view must live
// until that eye is drawn again. shares: % of the rebuilt eye from its own last frame / invented / nothing / refused as moved.
int vrc_recon_tint();
bool vrc_recon_prepare(ID3D11Device* d);   // build the shaders (any thread, once, before the first build)
void vrc_recon_object_motion(ID3D11ShaderResourceView* v);
void vrc_recon_shares(double o[4]);
void vrc_recon_forget();             // drop both eyes' histories (mode change, load, cut)
// Before DLSS (or no DLSS): pic = the drawn eye's picture (copied), depth at the same size; Pd and Po carry the SAME jitter.
// Returns the rebuilt eye's picture (+ its own R32F depth) at the picture's size.
bool vrc_recon_build(ID3D11DeviceContext* c, int drawn, ID3D11Texture2D* pic, ID3D11Resource* depth, const float* Vd, const float* Pd,
                     const float* Vo, const float* Po, ID3D11Texture2D** outCol, ID3D11Resource** outDepth);
// After DLSS: dlssPic = the drawn eye's DLSS output (viewed, not copied); depth at render size; PdJ jittered, PdU and Po without jitter.
bool vrc_recon_build_post(ID3D11DeviceContext* c, int drawn, ID3D11Texture2D* dlssPic, ID3D11Resource* depth, const float* Vd,
                          const float* PdJ, const float* PdU, const float* Vo, const float* Po, ID3D11Texture2D** outCol);
const char* vrc_recon_diag();        // one status line (call once a second)
bool vrc_recon_cmd(const char* line);// "recon 0|1", "recon <key> N", "recon preset N"
void vrc_recon_load(const char* ini); // stereo=recon and recon_<key>=N
void vrc_recon_set_render_size(int eye, unsigned w, unsigned h);
void vrc_recon_set_evals_total(long n);

// ---- shared with the D3D12 runner (recon12.h) ----
struct ReconSizes { UINT w, h, dw, dh; };                                     // drawn picture w,h; its depth dw,dh
struct ReconHist { bool ok; UINT dw, dh; const double* V; const double* P; double ju = 0, jv = 0; double obj_ticks = 0; }; // ju, jv: its depth's nudge (uv); the rebuilt eye's own last real frame
// Fills the 128-float constant block of one rebuild (and logs lens changes). False = singular matrices.
bool vrc_recon_pack(int drawn, bool post, bool hist, const ReconSizes& d, const ReconHist& h,
                    const double VD[16], const double PD[16], const double PDU[16], const double VO[16], const double PO[16],
                    float* cb, bool* histOkOut, bool* countingOut);
const char* vrc_recon_hlsl();         // the rebuild's compute shaders (entries forward, lfmatch, resolve; cs_5_0)
bool vrc_recon_history_on();          // `recon history`
unsigned long long vrc_recon_next_frame(int drawnEye);  // counts one rebuild (frame number used by the history age test)
