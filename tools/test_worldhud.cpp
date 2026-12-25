// Offline check of the world-attached HUD (no game): sheet switching on a real D3D11 device, the headset shader, the depth maths.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <string>
#include <fstream>
#include <sstream>
#include <vector>
#include "MinHook.h"
namespace gt { FILE* f = nullptr; static bool On() { return false; } }
namespace rlog { template <class... A> static void Write(const char* k, A... a) { printf("   log: "); printf(k, a...); printf("\n"); } }
namespace {
#include "../src/menupage.hpp"
#include "../src/hudsheet.hpp"
}
static int bad = 0; static void Check(const char* n, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", n); if (!ok) bad++; }
static UINT Px(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* t, int x, int y) {
    D3D11_TEXTURE2D_DESC q; t->GetDesc(&q); q.Usage = D3D11_USAGE_STAGING; q.BindFlags = 0; q.CPUAccessFlags = D3D11_CPU_ACCESS_READ; q.MiscFlags = 0;
    ID3D11Texture2D* s; d->CreateTexture2D(&q, 0, &s); c->CopyResource(s, t); D3D11_MAPPED_SUBRESOURCE m; c->Map(s, 0, D3D11_MAP_READ, 0, &m);
    UINT v = *(UINT*)((char*)m.pData + y * m.RowPitch + x * 4); c->Unmap(s, 0); s->Release(); return v; }
int main() {
    MH_Initialize(); ID3D11Device* d; ID3D11DeviceContext* c;
    if (FAILED(D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &d, 0, &c))) return 2;
    hs::Install(d); hs::screenW = 3840; hs::screenH = 2160;
    auto mk = [&](DXGI_FORMAT f, ID3D11Texture2D** t, ID3D11RenderTargetView** v) { D3D11_TEXTURE2D_DESC q{ 1920, 1080, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE }; d->CreateTexture2D(&q, 0, t); d->CreateRenderTargetView(*t, 0, v); };
    ID3D11Texture2D *sheet, *ui; ID3D11RenderTargetView *sv, *uv; mk(DXGI_FORMAT_R8G8B8A8_UNORM, &sheet, &sv); mk(DXGI_FORMAT_R11G11B10_FLOAT, &ui, &uv); hs::sheet = sheet;
    const char* src = "float4 k:register(b0); float4 vs(uint i:SV_VertexID):SV_Position{return float4(float2((i<<1)&2,i&2)*float2(2,-2)+float2(-1,1),0,1);} float4 ps():SV_Target{return k;}";
    ID3DBlob *b1, *b2; D3DCompile(src, strlen(src), 0, 0, 0, "vs", "vs_5_0", 0, 0, &b1, 0); D3DCompile(src, strlen(src), 0, 0, 0, "ps", "ps_5_0", 0, 0, &b2, 0);
    ID3D11VertexShader* V; ID3D11PixelShader* P; d->CreateVertexShader(b1->GetBufferPointer(), b1->GetBufferSize(), 0, &V); d->CreatePixelShader(b2->GetBufferPointer(), b2->GetBufferSize(), 0, &P);
    D3D11_BUFFER_DESC bd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; ID3D11Buffer* B; d->CreateBuffer(&bd, 0, &B);
    c->VSSetShader(V, 0, 0); c->PSSetShader(P, 0, 0); c->PSSetConstantBuffers(0, 1, &B); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_RASTERIZER_DESC rd{ D3D11_FILL_SOLID, D3D11_CULL_NONE }; rd.ScissorEnable = TRUE; rd.DepthClipEnable = TRUE; ID3D11RasterizerState* R; d->CreateRasterizerState(&rd, &R); c->RSSetState(R);
    auto piece = [&](int tag, float r, float g, float bl, LONG x) { D3D11_VIEWPORT v{ 0, 0, 3840.0f + tag * hs::kTag, 2160, 0, 1 }; c->RSSetViewports(1, &v); D3D11_RECT s{ x, 200, x + 400, 600 }; c->RSSetScissorRects(1, &s); float k[4] = { r, g, bl, 1 }; c->UpdateSubresource(B, 0, 0, k, 0, 0); c->Draw(3, 0); };
    for (int frame = 0; frame < 3; frame++) {
        c->OMSetRenderTargets(1, &sv, 0); c->OMSetRenderTargets(1, &uv, 0);
        piece(0, 1, 0, 0, 0); piece(1, 0, 1, 0, 1000); piece(0, 1, 0, 0, 2000); if (frame != 1) piece(2, 0, 0, 1, 3000); piece(0, 1, 0, 0, 3400);
        c->OMSetRenderTargets(1, &sv, 0);
        ID3D11Texture2D* t0 = hs::Take(); ID3D11Texture2D *t1 = hs::TakeWorld(1), *t2 = hs::TakeWorld(2);
        Check("fixed HUD sheet delivered", t0 != nullptr); if (!t0) break;
        Check("fixed pieces in sheet 0, before and after world pieces", Px(d, c, t0, 100, 200) == 0xff0000ff && Px(d, c, t0, 1100, 200) == 0xff0000ff && Px(d, c, t0, 1750, 200) == 0xff0000ff);
        Check("prompt is not in sheet 0", Px(d, c, t0, 600, 200) == 0);
        Check("prompt in sheet 1, right place and size", t1 && Px(d, c, t1, 600, 200) == 0xff00ff00 && Px(d, c, t1, 495, 200) == 0 && Px(d, c, t1, 705, 200) == 0 && Px(d, c, t1, 600, 305) == 0);
        if (frame == 1) Check("sheet 2 reported empty when nothing drawn", t2 == nullptr); else Check("marker in sheet 2 only", t2 && Px(d, c, t2, 1600, 200) == 0xffff0000 && Px(d, c, t0, 1600, 200) == 0);
    }
    // a shadow atlas viewport must pass through untouched
    { D3D11_VIEWPORT a{ 0, 0, 16384, 16384, 0, 1 }, g{}; UINT n = 1; c->RSSetViewports(1, &a); c->RSGetViewports(&n, &g); Check("shadow atlas viewport untouched", g.Width == 16384 && g.Height == 16384); }
    // the headset shader, straight out of xr_host.cpp
    { std::ifstream f("src/xr_host.cpp", std::ios::binary); std::stringstream ss; ss << f.rdbuf(); std::string s = ss.str(); size_t a = s.find("kStageShader = R\"(") + 18, e = s.find(")\";", a); s = s.substr(a, e - a);
      ID3DBlob *o = 0, *er = 0; HRESULT h1 = D3DCompile(s.data(), s.size(), 0, 0, 0, "vs", "vs_5_0", 0, 0, &o, &er); if (er) printf("%s\n", (char*)er->GetBufferPointer()); er = 0;
      HRESULT h2 = D3DCompile(s.data(), s.size(), 0, 0, 0, "ps", "ps_5_0", 0, 0, &o, &er); if (er) printf("%s\n", (char*)er->GetBufferPointer()); Check("headset shader compiles", SUCCEEDED(h1) && SUCCEEDED(h2)); }
    // depth maths: the sheet's object point must land where the world picture shows that object, any eye position
    { double worst = 0; const double p = 3.1, g = 5.2;
      for (double z : { 2.5, 5.2, 9.0, 13.0, 40.0 }) for (double X : { -2.0, 0.3, 1.5 }) for (double ex : { -0.12, 0.0, 0.12, 0.5 }) for (double ez : { -1.0, 0.0, 0.8 }) {
          const double img = p * (X - ex) / (z + ez), scale = g / (g + ez), off = -ex * p / (g + ez), world = (img - off) / scale;   // uvx mapping of main.cpp, inverted
          const double s = p * X / z, e = ex * p, k = z / (z + ez) * (g + ez) / g, o = e * (1 - (g + ez) / (z + ez)) / g; worst = fmax(worst, fabs(s * k + o - world)); }
      printf("   worst difference %.2e of half a window\n", worst); Check("marker lands on its object", worst < 1e-6); }
    printf(bad ? "%d FAILED\n" : "ALL PASS\n", bad); return bad;
}
