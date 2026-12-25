#pragma once
#include <windows.h>
#include <d3d11.h>
#include <functional>
#include <string>

#include "config.h"
#include "xr_host.h"

struct VrMenuCallbacks {
    std::function<void(const VrConfig&)> onConfigChanged;
    std::function<void()> onRecenter;
    std::function<void()> onSaveConfig;
    std::function<void()> onRunEyeCheck;
    std::function<void()> onSaveStereoShot;
    std::function<void(bool)> onMenuOpenChanged;
    std::function<void(int, int)> onTest;       // TESTS tab: which switch, new value
    std::function<int(int)> testValue;          // TESTS tab: its value now
    std::function<std::string()> statusLine;   // one plain line about what the mod is doing (shown under the header)
};

struct VrLiveMetrics {
    float fps = 0.0f;
    float eyeCpuMs = 0.0f;
    float gameSpeed = 1.0f;
    float focusDist = 0.0f;
    int stageW = 0, stageH = 0;   // each eye's finished picture
    int drawW = 0, drawH = 0;     // what the game drew before enlarging it
    float sent = 0;               // frames per second handed to the headset software = what Virtual Desktop counts
    std::string stereo;           // how the second eye is made right now
};

class VrMenu {
public:
    void Init(const VrConfig& cfg, VrMenuCallbacks cbs);
    void Shutdown();
    void SetRawXInputFn(void* fn);

    // Poll XInput (all 4 slots) + keyboard (Insert, Arrows, Enter, Esc, PgUp/PgDn)
    // Returns true if the menu is currently open.
    bool PollInput(bool forceToggle = false);
    bool IsOpen() const;
    void SetOpen(bool open);
    void SetTab(int tab);
    void UpdateConfig(const VrConfig& cfg);
    void UpdateMetrics(const VrLiveMetrics& metrics, const XrHostStats& xrStats);

    // Called from XrHost's D3D11 worker thread to draw the menu into its offscreen texture
    void DrawD3D11(ID3D11Device* dev, ID3D11DeviceContext* ctx, int w, int h, bool& outVisible);

private:
    struct Impl;
    Impl* m_impl = nullptr;
};
