// Does the headset side ever read a picture the graphics card has not finished? Same set-up as the mod: two D3D11 devices, a ring of shared
// textures, copy + Flush + "ready", reader at 90 Hz. Every picture is one flat number, so an older picture is recognised for certain.
//   old   = the slot counts as ready as soon as the copy was ASKED for (every build up to 87151a6b)
//   fence = only when the graphics card says the copy is DONE (fence value)
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "winmm.lib")
static const int N = 7, W = 1618, H = 910;
static double Now() { LARGE_INTEGER a, f; QueryPerformanceCounter(&a); QueryPerformanceFrequency(&f); return a.QuadPart * 1000.0 / f.QuadPart; }
struct Slot { ID3D11Texture2D *w = nullptr, *r = nullptr; uint64_t seq = 0, fence = 0; double at = 0; };
int main(int argc, char** argv) {   // any argument = the short repeat run of the heavy cases
    const bool heavy = argc > 1; timeBeginPeriod(1);
    ID3D11Device *g = nullptr, *x = nullptr; ID3D11DeviceContext *gc = nullptr, *xc = nullptr;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g, nullptr, &gc);
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &x, nullptr, &xc); if (!g || !x) return puts("no device"), 1;
    ID3D11Device5* g5 = nullptr; ID3D11DeviceContext4* gc4 = nullptr; ID3D11Fence* fence = nullptr;
    g->QueryInterface(IID_PPV_ARGS(&g5)); gc->QueryInterface(IID_PPV_ARGS(&gc4)); if (!g5 || !gc4 || FAILED(g5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return puts("no fence"), 1;
    Slot s[N]; D3D11_TEXTURE2D_DESC t{}; t.Width = W; t.Height = H; t.MipLevels = t.ArraySize = 1; t.Format = DXGI_FORMAT_R8G8B8A8_UNORM; t.SampleDesc.Count = 1; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* eye = nullptr; ID3D11RenderTargetView* rtv = nullptr; g->CreateTexture2D(&t, nullptr, &eye); g->CreateRenderTargetView(eye, nullptr, &rtv);
    t.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    for (auto& q : s) { x->CreateTexture2D(&t, nullptr, &q.r); IDXGIResource* d = nullptr; q.r->QueryInterface(IID_PPV_ARGS(&d)); HANDLE h = nullptr; d->GetSharedHandle(&h); d->Release(); g->OpenSharedResource(h, IID_PPV_ARGS(&q.w)); }
    D3D11_TEXTURE2D_DESC st{}; st.Width = st.Height = 4; st.MipLevels = st.ArraySize = 1; st.Format = t.Format; st.SampleDesc.Count = 1; st.Usage = D3D11_USAGE_STAGING; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ID3D11Texture2D* stg = nullptr; x->CreateTexture2D(&st, nullptr, &stg);
    const char* src = "RWTexture2D<float4> o:register(u0);cbuffer c:register(b0){uint n;};[numthreads(8,8,1)]void main(uint3 i:SV_DispatchThreadID){float a=i.x*.01;[loop]for(uint k=0;k<n;k++)a=sin(a*1.7+k);o[i.xy]=a;}";
    ID3DBlob *b = nullptr, *e = nullptr; if (FAILED(D3DCompile(src, strlen(src), 0, 0, 0, "main", "cs_5_0", 0, 0, &b, &e))) return puts("shader"), 1; ID3D11ComputeShader* cs = nullptr; g->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs);
    D3D11_TEXTURE2D_DESC wd = t; wd.MiscFlags = 0; wd.BindFlags = D3D11_BIND_UNORDERED_ACCESS; wd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; ID3D11Texture2D* wt = nullptr; ID3D11UnorderedAccessView* uav = nullptr; g->CreateTexture2D(&wd, nullptr, &wt); g->CreateUnorderedAccessView(wt, nullptr, &uav);
    D3D11_BUFFER_DESC cd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; ID3D11Buffer* cb = nullptr; g->CreateBuffer(&cd, nullptr, &cb);
    uint64_t fv = 0; auto work = [&](UINT n) { UINT c[4] = { n }; gc->UpdateSubresource(cb, 0, nullptr, c, 0, 0); gc->CSSetShader(cs, nullptr, 0); gc->CSSetConstantBuffers(0, 1, &cb); gc->CSSetUnorderedAccessViews(0, 1, &uav, nullptr); gc->Dispatch(W / 8, H / 8, 1); };
    auto wait = [&](uint64_t v) { while (fence->GetCompletedValue() < v) Sleep(0); };
    auto timed = [&](UINT n) { double t0 = Now(); for (int i = 0; i < 6; i++) work(n); gc4->Signal(fence, ++fv); gc->Flush(); wait(fv); return (Now() - t0) / 6; };
    timed(50); UINT base = 200; double ms = timed(base); while (ms < 4 && base < 200000) { base *= 2; ms = timed(base); }
    printf("graphics work: %u loops = %.1f ms\n", base, ms); int bad = 0;
    uint64_t seq = 0;
    for (int round = 0; round < (heavy ? 5 : 1); round++) for (double load : { 4.0, 9.0, 11.5, 13.0, 16.0 }) for (int ahead : { 1, 2 }) for (int hold : { 1, 2 }) for (int mode = 0; mode < 2; mode++) {
        if (heavy && (load < 13 || (mode == 1 && round) )) continue;
        const UINT n = (UINT)(base * load / ms); std::mutex mx; std::atomic<bool> stop{ false }; int latest = -1; const uint64_t first = seq + 1;
        std::thread game([&] {
            uint64_t q[4] = {}; int w = 0, f = 0; double next = Now();
            while (!stop) {
                while (Now() < next) Sleep(0); next = max(next + 1000.0 / 90, Now() - 11);
                wait(q[(f + 4 - ahead) & 3]);   // a game may run `ahead` frames in front of the graphics card
                work(n); const uint64_t id = ++seq; const float c[4] = { (id & 255) / 255.f, ((id >> 8) & 255) / 255.f, 0, 1 }; gc->ClearRenderTargetView(rtv, c);
                std::lock_guard<std::mutex> l(mx); gc->CopySubresourceRegion(s[w].w, 0, 0, 0, 0, eye, 0, nullptr); gc4->Signal(fence, ++fv); gc->Flush(); s[w].seq = id; s[w].fence = fv; s[w].at = Now(); q[f++ & 3] = fv; latest = w; w = (w + 1) % N;
            } wait(fv);
        });
        int reads = 0, stale = 0, backwards = 0, late = 0; uint64_t shown = 0, lastSeen = 0; const double t0 = Now(); double tick = t0;
        while (Now() - t0 < 1500) {
            tick += 1000.0 / 90; while (Now() < tick) Sleep(0); int best = -1;
            { std::lock_guard<std::mutex> l(mx); const uint64_t done = fence->GetCompletedValue(); for (int i = 0; i < N; i++) if (s[i].seq >= first && Now() - s[i].at >= (hold - 1) * 11.111 && (mode == 0 || s[i].fence <= done) && (best < 0 || s[i].seq > s[best].seq)) best = i; }
            if (best < 0 || Now() - t0 < 300) continue; const uint64_t want = s[best].seq; if (want < shown) continue; if (want == shown) { late++; }
            D3D11_BOX bx{ 0, 0, 0, 4, 4, 1 }; xc->CopySubresourceRegion(stg, 0, 0, 0, 0, s[best].r, 0, &bx); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(xc->Map(stg, 0, D3D11_MAP_READ, 0, &m))) continue; const uint8_t* p = (const uint8_t*)m.pData; const uint64_t got = p[0] | p[1] << 8; xc->Unmap(stg, 0);
            reads++; if (got != (want & 0xffff)) stale++; if (got < lastSeen) backwards++; lastSeen = got; shown = want;
        }
        stop = true; game.join(); if (mode == 1 && stale) bad++;
        printf("%s gpu %4.1f ms, %d ahead, delay %d, %-5s: %3d pictures, WRONG (older) %5.1f %%, went backwards %d, repeats %d\n", mode ? (stale ? "FAIL" : "PASS") : "info", load, ahead, hold, mode ? "fence" : "old", reads, 100.0 * stale / (reads ? reads : 1), backwards, late); fflush(stdout);
    }
    puts(bad ? "FAILED" : "ALL PASS"); return bad;
}
