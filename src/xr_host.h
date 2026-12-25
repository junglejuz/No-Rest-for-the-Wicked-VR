#pragma once
#include <windows.h>
#include <d3d11.h>
#include <cstdint>
#include <functional>
#include <string>

#include "config.h"

struct XrEyePose {
    float px, py, pz;
    float qx, qy, qz, qw;
    float left, right, up, down; // FOV angles in radians
};

struct XrFramePose {
    uint64_t frameSeq = 0;
    uint64_t tick = 0;       // headset display ticks since the session began (missed ones are counted too)
    double tickSec = 0.0;    // measured length of one tick
    bool running = false;
    bool shouldRender = false;
    bool viewsValid = false;
    int sessionState = 0;
    float periodMs = 11.111f;
    XrEyePose eye[2]{};
    // Stage room pose (centre + yaw quaternion)
    float stageCx = 0.0f, stageCy = 0.0f, stageCz = -1.15f;
    float stageW = 2.20f, stageH = 0.928f;
    float stageQy = 0.0f, stageQw = 1.0f;
    float viewPx = 0.0f, viewPy = 0.0f, viewPz = 0.0f;
    float viewQy = 0.0f, viewQw = 1.0f;
    // Per-eye window mapping applied when the eye picture is drawn (off-axis done in 2D, NrtwVR run 5):
    // image ndc = stage ndc * (sx, sy) + (ox, oy). Identity = {1,0,1,0}.
    float uvx[2][4] = { {1.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 0.0f} };
    // World-attached HUD (worldhud.hpp). eyeOff = eye offset from the game camera: right x p00, up x p11, back (game metres); glass = depth of the stage glass.
    float eyeOff[2][3]{}; float glass = 0.0f;
    static constexpr int kAnchors = 24;
    struct Anchor { float u, v, z; int sheet; } anchor[kAnchors]{};   // place on the sheet (0..1, y down) and depth from the camera
    int anchors = 0;
};

struct XrHostStats {
    int state = 0; // 0=Off, 1=Starting, 2=Ready, 3=Failed
    int sessionState = 0;
    bool focused = false;
    bool isVirtualDesktop = false;
    bool isSteamVR = false;
    int activeLayerMode = 1; // 1=Steady projection, 0=Floating panels
    int recW = 0, recH = 0;
    float periodMs = 11.111f;
    float eyeTanSpan = 2.0f;
    uint64_t xrFrames = 0;
    uint64_t submittedPairs = 0;
    uint64_t repeatedPairs = 0;
    std::string runtimeName;
    std::string systemName;
    std::string statusText;
};

class XrHost {
public:
    using MenuDrawFn = std::function<void(ID3D11Device*, ID3D11DeviceContext*, int, int, bool&)>;

    bool Start(const std::string& modDir, const VrConfig& cfg, int stageTexW, int stageTexH, MenuDrawFn menuDraw);
    void Stop();

    // Update live settings (stage size/distance, sharpen, picture mode, surround, menu)
    void UpdateConfig(const VrConfig& cfg);
    void RequestRecenter();
    void RequestEyeDump(const std::string& basePath);

    // Called from game's main thread at the start of ScsRenderPipeline.Render:
    // Waits (bounded) for the next headset frame tick and returns the pose to render both eyes with.
    bool BeginGameFrame(XrFramePose& outPose, DWORD timeoutMs = 20);
    // start of a game frame: wait for a tick at least `step` after the last one taken. false = no headset frame came
    bool WaitTick(uint64_t& tick, double& tickSec, int step, int cushion, DWORD timeoutMs, int& late);   // late = ticks already behind
    void SetHold(int ticks);        // -1 = automatic, 0 = show the newest pair, 1..4 = show a pair that many ticks after its own
    void SetMenuLook(bool on);   // the panel opens where the player faces (off = over the game window)
    void SetDoneCheck(bool on);     // show a pair only when the graphics card has finished it
    bool DoneCheck() const;
    uint64_t Unfinished() const;    // how often the pair that was due was not finished yet (counted either way)
    std::string HoldText();

    // Called from Unity's render thread (via CommandBuffer.IssuePluginEvent):
    // Copies Unity's eyeRT[0] and eyeRT[1] into the next free slot of the 4-slot shared ring
    // and attaches the exact XrFramePose they were rendered with.
    void CopyFromGameRenderThread(ID3D11Texture2D* gameEye0, ID3D11Texture2D* gameEye1, const XrFramePose& renderedPose);

    // Game HUD sheet (latest wins), from the game's render thread; drawn as its own panel in front of the stage
    // Call BEFORE CopyFromGameRenderThread of the same frame, so both travel together. sheet 0 = fixed HUD, 1 / 2 = world-attached pieces,
    // 3 = health bar (nullptr = nothing drawn there this frame; no sheet 0 = the last HUD stays)
    static constexpr int kHudSheets = 4;
    void PrepareHud(int w, int h, bool page);   // make the headset's HUD pictures now, so the first one shown is there
    void CopyHudFromGameRenderThread(ID3D11Texture2D* const sheets[kHudSheets], bool page = false);   // page: a menu page, any size, sheet 0 only

    // Notify host if game's stage texture resolution changed (e.g. 16:9 splash -> 21:9 gameplay)
    void ResizeStageTextures(int newW, int newH);

    // Query status & recommended stage size
    XrHostStats GetStats() const;
    bool IsReady() const;
    int RecommendedStageWidth(float stageWidth, float stageDistance, float resScale) const;

private:
    struct Impl;
    Impl* m_impl = nullptr;
};
