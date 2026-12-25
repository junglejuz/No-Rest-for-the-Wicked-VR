// Offline checks of the panel's new switches: 1) the game's own values survive (gamefx.hpp), 2) settings file round trip, 3) the picture shader's colour maths and "sharpen 0 = untouched",
// on the real card with the shader text taken from src/xr_host.cpp. Run from the project folder.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <sstream>
#include "../src/config.h"
#include "../src/gamefx.hpp"
static int bad = 0;
#include "../src/menu_place.hpp"
#include <cstdlib>
static void Check(const char* n, bool ok) { printf("%s  %s\n", ok ? "PASS" : "FAIL", n); bad += !ok; }
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);   // buffered lines got lost at exit once a D3D device had been used
    {
        uint8_t o[16] = {}; uint32_t v = 2; memcpy(o + 4, &v, 4); o[8] = 1; o[9] = 77; fx::Field m{"mode", 4}, b{"blur", 1}; m.off = 4; b.off = 8;
        auto M = [&] { uint32_t x; memcpy(&x, o + 4, 4); return x; };
        fx::Hold(m, o, true, 4); fx::Hold(b, o, true, 0); Check("held", M() == 4 && o[8] == 0 && o[9] == 77);
        fx::Hold(m, o, true, 1); Check("other choice", M() == 1); fx::Hold(m, o, false, 0); Check("game's own value back", M() == 2);
        fx::Hold(b, o, true, 0); fx::Hold(b, o, false, 0); Check("blur back on", o[8] == 1);
        fx::Hold(m, o, true, 4); v = 3; memcpy(o + 4, &v, 4); fx::Hold(m, o, true, 4); Check("game changed it: ours again", M() == 4); fx::Hold(m, o, false, 0); Check("and its NEW value back", M() == 3);
        fx::Hold(m, o, true, 4); v = 0; memcpy(o + 4, &v, 4); fx::Hold(m, o, false, 0); Check("changed at the same moment: left alone", M() == 0);
    }
    {
        char dir[MAX_PATH]; GetTempPathA(MAX_PATH, dir); const std::string p = std::string(dir) + "nrtw_cfg_test.ini"; DeleteFileA(p.c_str());
        VrConfig a; a.upscale = 1; a.brightness = 1.2f; a.contrast = 0.9f; a.colour = 1.3f; a.motionBlur = true; a.depthBlur = a.reflections = a.fogLight = a.bounceLight = false; a.halfRate = true; a.stageHeight = -0.4f; a.cameraShake = 0.5f; a.cameraDist = 0.8f; a.resScale = 1.75f; a.hudWorld = 0; a.Save(p);
        VrConfig b; b.Load(p); auto eq = [](float x, float y) { return fabsf(x - y) < 0.006f; };
        Check("settings file round trip", b.upscale == 1 && eq(b.brightness, 1.2f) && eq(b.contrast, .9f) && eq(b.colour, 1.3f) && b.motionBlur && !b.depthBlur && !b.reflections && !b.fogLight && !b.bounceLight && b.halfRate && eq(b.stageHeight, -.4f) && eq(b.cameraShake, .5f) && eq(b.cameraDist, .8f) && eq(b.resScale, 1.75f) && b.hudWorld == 0);
        { std::ofstream f(p, std::ios::trunc); f << "[Picture]\r\nResolutionScale=1.00\r\n"; } VrConfig c; c.Load(p); Check("old settings file: sane defaults", !c.motionBlur && c.depthBlur && c.reflections && c.fogLight && c.bounceLight && c.upscale == 1 && c.brightness == 1 && c.cameraDist == 1 && !c.halfRate);
        DeleteFileA(p.c_str());
    }
    std::ifstream in("src/xr_host.cpp"); std::stringstream ss; ss << in.rdbuf(); std::string t = ss.str(); size_t i = t.find("kCasShader = R\"("); if (i == std::string::npos) { puts("FAIL shader text not found"); return 1; }
    i = t.find('(', i) + 1; t = t.substr(i, t.find(")\";", i) - i);
    ID3D11Device* d = nullptr; ID3D11DeviceContext* x = nullptr; ID3DBlob *v = nullptr, *p = nullptr, *e = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &x))) return 1;
    D3DCompile(t.data(), t.size(), "cas", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &e); D3DCompile(t.data(), t.size(), "cas", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &e);
    if (!v || !p) { printf("FAIL shader: %s\n", e ? (char*)e->GetBufferPointer() : "?"); return 1; }
    ID3D11VertexShader* vs; ID3D11PixelShader* ps; d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs); d->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps);
    const int N = 16; uint8_t img[N * N * 4]; for (int k = 0; k < N * N; k++) { img[k * 4] = (uint8_t)(k * 37 % 200 + 20); img[k * 4 + 1] = (uint8_t)(k * 91 % 200 + 20); img[k * 4 + 2] = (uint8_t)(k * 13 % 200 + 20); img[k * 4 + 3] = 255; }
    D3D11_TEXTURE2D_DESC td{ N, N, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 }; D3D11_SUBRESOURCE_DATA sd{ img, N * 4, 0 };
    ID3D11Texture2D *src, *rt, *st; ID3D11ShaderResourceView* sv; ID3D11RenderTargetView* rv; d->CreateTexture2D(&td, &sd, &src); d->CreateShaderResourceView(src, nullptr, &sv);
    td.BindFlags = D3D11_BIND_RENDER_TARGET; d->CreateTexture2D(&td, nullptr, &rt); d->CreateRenderTargetView(rt, nullptr, &rv); td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d->CreateTexture2D(&td, nullptr, &st);
    D3D11_BUFFER_DESC bd{ 48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; ID3D11Buffer* cb; d->CreateBuffer(&bd, nullptr, &cb);
    D3D11_SAMPLER_DESC smp{}; smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; ID3D11SamplerState* sa; d->CreateSamplerState(&smp, &sa);
    auto Worst = [&](float amount, float b, float c, float s) {   // largest difference from the same maths done here
        float prm[12] = { amount, 1.f / N, 1.f / N, 0, 1, 0, 1, 0, b, c, s, 0 }; x->UpdateSubresource(cb, 0, nullptr, prm, 0, 0);
        D3D11_VIEWPORT vp{ 0, 0, N, N, 0, 1 }; x->RSSetViewports(1, &vp); x->OMSetRenderTargets(1, &rv, nullptr); x->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); x->VSSetShader(vs, nullptr, 0); x->PSSetShader(ps, nullptr, 0);
        x->PSSetConstantBuffers(0, 1, &cb); x->PSSetSamplers(0, 1, &sa); x->PSSetShaderResources(0, 1, &sv); x->Draw(3, 0); x->CopyResource(st, rt); D3D11_MAPPED_SUBRESOURCE m; x->Map(st, 0, D3D11_MAP_READ, 0, &m); float w = 0;
        for (int k = 0; k < N * N; k++) { const uint8_t* q = (uint8_t*)m.pData + k / N * m.RowPitch + k % N * 4; float g[3], l; for (int j = 0; j < 3; j++) g[j] = (img[k * 4 + j] / 255.f - .5f) * c + .5f; l = g[0] * .2126f + g[1] * .7152f + g[2] * .0722f;
            for (int j = 0; j < 3; j++) { float r = (l + (g[j] - l) * s) * b; r = r < 0 ? 0 : r > 1 ? 1 : r; w = fmaxf(w, fabsf(r * 255 - q[j])); } }
        x->Unmap(st, 0); return w; };
    Check("100 / 100 / 100 and sharpen 0: picture untouched", Worst(0, 1, 1, 1) <= 1); Check("brightness 130", Worst(0, 1.3f, 1, 1) <= 1); Check("contrast 60", Worst(0, 1, .6f, 1) <= 1); Check("colour 0 (black and white)", Worst(0, 1, 1, 0) <= 1);
    Check("all three", Worst(0, .8f, 1.4f, 1.7f) <= 1); Check("sharpen 100 does change it (control)", Worst(1, 1, 1, 1) > 5);
    {   // the panel's place: turn a head by yaw, then pitch, then roll; the panel must sit at that yaw, whatever the pitch
        bool ok = true; for (int y = -170; y <= 170; y += 20) for (int p = -80; p <= 80; p += 20) for (int r : { -15, 0, 15 }) {
            const float R = 3.14159265f / 360, a = sinf(y * R), b = cosf(y * R), c = sinf(p * R), d = cosf(p * R), e = sinf(r * R), f = cosf(r * R);
            const float x = b * c, yy = a * d, z = -a * c, w = b * d;   // yaw * pitch
            MenuPlace m; m.At(1, 2, x * f + yy * e, yy * f - x * e, z * f + w * e, w * f - z * e); float cx, cz; m.Centre(1.6f, cx, cz);
            const float want = y * 2 * R, off = hypotf(cx - (1 - 1.6f * sinf(want)), cz - (2 - 1.6f * cosf(want)));
            if (off > (r ? 0.75f : 0.001f) || (abs(p) <= 40 && off > 0.36f)) { ok = false; printf("  yaw %d pitch %d roll %d: %.3f m off\n", y, p, r, off); }
        }
        Check("panel opens where you face, at any look up or down", ok);
    }
    puts(bad ? "FAILED" : "ALL PASS"); return bad;
}
