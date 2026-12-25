// Offline preview of the NrtwVR panel: draws each tab into a 1440x1080 D3D11 texture (same size and path as in the
// headset) and saves BMPs, so the look can be checked without the game. Build target: panel_preview (CMake option).
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <string>
#include <vector>
#include "../src/vr_menu.h"
#include "../src/log.h"

static void SaveBmp(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const std::string& path) {
    D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ID3D11Texture2D* stg = nullptr;
    dev->CreateTexture2D(&td, nullptr, &stg);
    ctx->CopyResource(stg, tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m);
    int w = (int)td.Width, h = (int)td.Height, stride = w * 3 + ((4 - (w * 3) % 4) % 4);
    FILE* f = nullptr; fopen_s(&f, path.c_str(), "wb");
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + stride * h;
    ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 24;
    fwrite(&fh, 1, sizeof(fh), f); fwrite(&ih, 1, sizeof(ih), f);
    std::vector<uint8_t> row(stride, 0);
    for (int y = 0; y < h; y++) {
        const uint8_t* s = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
        for (int x = 0; x < w; x++) { row[x * 3] = s[x * 4 + 2]; row[x * 3 + 1] = s[x * 4 + 1]; row[x * 3 + 2] = s[x * 4]; }
        fwrite(row.data(), 1, stride, f);
    }
    fclose(f);
    ctx->Unmap(stg, 0); stg->Release();
}

int main(int argc, char** argv) {
    std::string outDir = argc > 1 ? argv[1] : ".";
    rlog::Init(outDir, "panel_preview.log");
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return 1;
    D3D11_TEXTURE2D_DESC td{};
    const int H = argc > 2 ? atoi(argv[2]) : 1080;   // taller = see the rows below the fold
    td.Width = 1440; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* tex = nullptr; dev->CreateTexture2D(&td, nullptr, &tex);
    ID3D11RenderTargetView* rtv = nullptr; dev->CreateRenderTargetView(tex, nullptr, &rtv);

    VrConfig cfg; cfg.tests = GetEnvironmentVariableA("PANEL_TESTS", nullptr, 0) > 0;
    VrMenu menu;
    VrMenuCallbacks cbs;
    cbs.statusLine = []() { return std::string("headset running, 2 eye views"); };
    static int tv[16] = {}; cfg.stereoWay = argc > 3 ? 0 : 1;
    cbs.onTest = [](int w, int v) { tv[w & 15] = v; };
    cbs.testValue = [](int w) { return tv[w & 15]; };
    menu.Init(cfg, cbs);
    menu.SetOpen(true);
    VrLiveMetrics lm{ 72.0f, 6.4f, 1.0f, 21.5f, 1618, 910, 1079, 607, 72.0f, "Stereo Rebuild running" };
    XrHostStats xs{}; xs.state = 2; xs.activeLayerMode = 1; xs.recW = 2064; xs.recH = 2208; xs.periodMs = 13.88f;
    xs.runtimeName = "VirtualDesktopXR"; xs.systemName = "Quest 3"; xs.submittedPairs = 12345;
    menu.UpdateMetrics(lm, xs);
    const char* names[5] = { "stage", "picture", "hud", "menu", "tests" };
    for (int tab = 0; tab < 5; tab++) {
        menu.SetTab(tab);
        for (int i = 0; i < 6; i++) {   // a few frames so focus / layout settle
            const float clear[4] = { 0, 0, 0, 1 };
            ctx->ClearRenderTargetView(rtv, clear);
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            D3D11_VIEWPORT vp{ 0, 0, 1440, (float)H, 0, 1 }; ctx->RSSetViewports(1, &vp);
            bool vis = false;
            menu.DrawD3D11(dev, ctx, 1440, H, vis);
        }
        SaveBmp(dev, ctx, tex, outDir + "\\panel_" + names[tab] + ".bmp");
        printf("saved panel_%s.bmp\n", names[tab]);
    }
    return 0;
}
