// Offline check of MENU3D (no game): a menu page is caught in its own see-through picture and never touches the eye picture.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <string>
#include "MinHook.h"
namespace gt { FILE* f = nullptr; static bool On() { return false; } }
namespace rlog { template <class... A> static void Write(const char* k, A... a) { printf("   log: "); printf(k, a...); printf("\n"); } }
namespace {
#include "../src/menupage.hpp"
#include "../src/hudsheet.hpp"
}
static int bad = 0; static void Check(const char* n, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", n); if (!ok) bad++; }
static ID3D11Device* d; static ID3D11DeviceContext* c;
static UINT Px(ID3D11Texture2D* t, int x, int y) {
    D3D11_TEXTURE2D_DESC q; t->GetDesc(&q); q.Usage = D3D11_USAGE_STAGING; q.BindFlags = 0; q.CPUAccessFlags = D3D11_CPU_ACCESS_READ; q.MiscFlags = 0;
    ID3D11Texture2D* s; d->CreateTexture2D(&q, 0, &s); c->CopyResource(s, t); D3D11_MAPPED_SUBRESOURCE m; c->Map(s, 0, D3D11_MAP_READ, 0, &m);
    UINT v = *(UINT*)((char*)m.pData + y * m.RowPitch + x * 4); c->Unmap(s, 0); s->Release(); return v; }
int main() {
    MH_Initialize(); if (FAILED(D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &d, 0, &c))) return 2;
    hs::Install(d); hs::screenW = 3840; hs::screenH = 2160;
    const UINT W = 1618, H = 910;   // the eye picture of JJ's last run
    auto mk = [&](DXGI_FORMAT f, UINT bind, ID3D11Texture2D** t) { D3D11_TEXTURE2D_DESC q{ W, H, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind }; d->CreateTexture2D(&q, 0, t); };
    ID3D11Texture2D *ui, *other, *eye, *z; mk(DXGI_FORMAT_R11G11B10_FLOAT, 40, &ui); mk(DXGI_FORMAT_R11G11B10_FLOAT, 40, &other); mk(DXGI_FORMAT_R8G8B8A8_UNORM, 40, &eye); mk(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL, &z);
    ID3D11RenderTargetView *uv, *ov, *ev; d->CreateRenderTargetView(ui, 0, &uv); d->CreateRenderTargetView(other, 0, &ov); d->CreateRenderTargetView(eye, 0, &ev); ID3D11DepthStencilView* dv; d->CreateDepthStencilView(z, 0, &dv);
    const char* src = "float4 k:register(b0); float4 vs(uint i:SV_VertexID):SV_Position{return float4(float2((i<<1)&2,i&2)*float2(2,-2)+float2(-1,1),0,1);} float4 ps():SV_Target{return k;}";
    ID3DBlob *b1, *b2; D3DCompile(src, strlen(src), 0, 0, 0, "vs", "vs_5_0", 0, 0, &b1, 0); D3DCompile(src, strlen(src), 0, 0, 0, "ps", "ps_5_0", 0, 0, &b2, 0);
    ID3D11VertexShader* V; ID3D11PixelShader* P; d->CreateVertexShader(b1->GetBufferPointer(), b1->GetBufferSize(), 0, &V); d->CreatePixelShader(b2->GetBufferPointer(), b2->GetBufferSize(), 0, &P);
    D3D11_BUFFER_DESC bd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; ID3D11Buffer* B; d->CreateBuffer(&bd, 0, &B);
    c->VSSetShader(V, 0, 0); c->PSSetShader(P, 0, 0); c->PSSetConstantBuffers(0, 1, &B); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_RASTERIZER_DESC rd{ D3D11_FILL_SOLID, D3D11_CULL_NONE }; rd.ScissorEnable = TRUE; rd.DepthClipEnable = TRUE; ID3D11RasterizerState* R; d->CreateRasterizerState(&rd, &R); c->RSSetState(R);
    D3D11_DEPTH_STENCIL_DESC dd{}; ID3D11DepthStencilState* D; d->CreateDepthStencilState(&dd, &D); c->OMSetDepthStencilState(D, 0);
    // in the units of the game's own screen (3840x2160), like its UI; full = the size of the picture itself, like scenery
    auto draw = [&](LONG x, LONG y, LONG w, LONG h, float r, float g, float b, float a, bool full = false) {
        D3D11_VIEWPORT v{ 0, 0, full ? (float)W : 3840.0f, full ? (float)H : 2160.0f, 0, 1 }; c->RSSetViewports(1, &v); D3D11_RECT s{ x, y, x + w, y + h }; c->RSSetScissorRects(1, &s);
        float k[4] = { r, g, b, a }; c->UpdateSubresource(B, 0, 0, k, 0, 0); c->Draw(3, 0); };
    const char* csrc = "RWTexture2D<float4> o:register(u0); [numthreads(1,1,1)] void main(){ o[uint2(0,0)]=0; }"; ID3DBlob* b3; D3DCompile(csrc, strlen(csrc), 0, 0, 0, "main", "cs_5_0", 0, 0, &b3, 0); ID3D11ComputeShader* gameCs; d->CreateComputeShader(b3->GetBufferPointer(), b3->GetBufferSize(), 0, &gameCs); c->CSSetShader(gameCs, 0, 0);
    for (int frame = 0; frame < 4; frame++) {
        const bool stillBound = frame == 1, hero = frame != 2, solid = frame != 3; pg::solid = solid; printf("-- frame %d%s%s%s\n", frame, stillBound ? ", picture already in use" : "", hero ? ", with a 3D character" : "", solid ? "" : ", solid step off");
        c->OMSetRenderTargets(1, &uv, dv); draw(0, 0, W, H, 0, 0, 1, 1, true);          // the world: blue
        if (!stillBound) c->OMSetRenderTargets(1, &ov, 0);
        pg::OnMark(hs::oRT, pg::kBegin, ui);
        if (!stillBound) c->OMSetRenderTargets(1, &uv, dv);
        draw(0, 0, 400, 400, 1, 0, 0, 1);                                                 // a solid red page part, top left
        draw(800, 0, 400, 400, 0.05f, 0.05f, 0.05f, 0.25f);                               // a see-through shade
        pg::OnMark(hs::oRT, pg::kHeroBegin, nullptr);
        if (hero) { ID3D11RenderTargetView* two[2] = { uv, ov }; c->OMSetRenderTargets(2, two, dv); draw(800, 400, 200, 200, 0, 1, 0, 0, true); }   // painted like scenery: no solidity
        pg::OnMark(hs::oRT, pg::kHeroEnd, nullptr);
        ID3D11RenderTargetView* now[2] = {}; ID3D11DepthStencilView* nz = nullptr; c->OMGetRenderTargets(2, now, &nz); ID3D11ComputeShader* kc = nullptr; c->CSGetShader(&kc, 0, 0);
        Check("the game's settings are put back", now[0] == pg::rtv && nz == dv && kc == gameCs && (!hero || now[1] == ov)); for (auto* x : now) if (x) x->Release(); if (nz) nz->Release(); if (kc) kc->Release();
        c->OMSetRenderTargets(1, &uv, dv); draw(3000, 1700, 400, 400, 1, 1, 0, 1);        // the page goes on after the character
        c->OMSetRenderTargets(1, &ev, 0); draw(0, 0, 100, 100, 1, 1, 1, 1, true);          // the game's last copy: another picture, untouched by us
        pg::OnMark(hs::oRT, pg::kEnd, nullptr);
        c->OMSetRenderTargets(1, &uv, dv); draw(1200, 300, 100, 100, 1, 0, 1, 1, true);   // the other eye reuses the picture afterwards
        ID3D11Texture2D* t = pg::Take(); Check("page delivered", t != nullptr); if (!t) break;
        const UINT world = Px(ui, 1500, 50);
        Check("the page never touches the world picture", world && Px(ui, 50, 50) == world && Px(ui, 380, 50) == world && Px(ui, 850, 450) == world && Px(ui, 1300, 750) == world);
        Check("page part in the right place and size", Px(t, 50, 50) == 0xff0000ff && Px(t, 165, 165) == 0xff0000ff && Px(t, 175, 50) == 0 && Px(t, 1300, 750) == 0xff00ffff);
        Check("see-through shade stays see-through", (Px(t, 380, 50) >> 24) == 64);
        Check("nothing where the page has nothing", Px(t, 700, 600) == 0 && Px(t, 1250, 350) == 0);
        if (hero) Check(solid ? "3D character is solid" : "3D character as painted", Px(t, 900, 500) == (solid ? 0xff00ff00 : 0x0000ff00)); else Check("no character, no change", Px(t, 900, 500) == 0);
        Check("last copy arrives", Px(eye, 50, 50) == 0xffffffff);
        Check("nothing left over for the next frame", pg::Take() == nullptr);
    }
    printf(bad ? "%d FAILED\n" : "ALL PASS\n", bad); return bad;
}
