#include "vr_menu.h"
#include "log.h"
#include "nrtw_panel_look.hpp"

#include <xinput.h>
#include <imgui.h>
#include <backends/imgui_impl_dx11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace {

constexpr int kTabCount = 5;
constexpr int kQuietFrom = 4; // TESTS sits quietly at the foot of the left section rail
static int TabCount(const VrConfig& c) { return c.tests ? kTabCount : kTabCount - 1; }   // TESTS only with [VR] Tests=1
constexpr const char* kTabs[kTabCount] = { "STAGE", "PICTURE", "HUD", "MENU", "TESTS" };

using fn_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
static fn_XInputGetState g_rawXInputOverride = nullptr;

static fn_XInputGetState GetXInputFn() {
    if (g_rawXInputOverride) return g_rawXInputOverride;
    static fn_XInputGetState fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const char* dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        for (auto* d : dlls) {
            HMODULE h = GetModuleHandleA(d);
            if (!h) h = LoadLibraryA(d);
            if (h) {
                fn = (fn_XInputGetState)GetProcAddress(h, "XInputGetState");
                if (fn) break;
            }
        }
    }
    return fn;
}

static double NowSeconds() {
    static LARGE_INTEGER freq{};
    static LARGE_INTEGER start{};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - start.QuadPart) / (double)freq.QuadPart;
}

// Per-frame ONESTEP slider state (XR render thread only)
thread_local int  g_stepDirThisFrame = 0;
thread_local bool g_sliderFocusedThisFrame = false;

static bool StepIntSlider(const char* id, int* v, int lo, int hi, const char* /*fmt*/) {
    const float w = ImGui::CalcItemWidth();
    ImGui::InvisibleButton(id, ImVec2(w > 20.0f ? w : 180.0f, 36.0f), ImGuiButtonFlags_EnableNav);
    const bool foc = ImGui::IsItemFocused();
    if (foc) {
        g_sliderFocusedThisFrame = true;
        if (g_stepDirThisFrame != 0) {
            const int step = 5;
            int nv = *v + g_stepDirThisFrame * step;
            nv = (int)(std::round(nv / (float)step) * step);
            nv = std::clamp(nv, lo, hi);
            if (nv != *v) {
                *v = nv;
                return true;
            }
        }
    }
    return false;
}

static bool StepFloatSlider(const char* id, float* v, float lo, float hi, const char* /*fmt*/) {
    const float w = ImGui::CalcItemWidth();
    ImGui::InvisibleButton(id, ImVec2(w > 20.0f ? w : 180.0f, 36.0f), ImGuiButtonFlags_EnableNav);
    const bool foc = ImGui::IsItemFocused();
    if (foc) {
        g_sliderFocusedThisFrame = true;
        if (g_stepDirThisFrame != 0) {
            const float step = (hi - lo) >= 2.0f ? 0.10f : 0.05f;
            float nv = std::clamp(*v + g_stepDirThisFrame * step, lo, hi);
            if (fabsf(nv - *v) > 1e-5f) {
                *v = nv;
                return true;
            }
        }
    }
    return false;
}

struct InputSnapshot {
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool accept = false;
    bool back = false;
    int  pendingTabDelta = 0;
    int  pendingStepDir = 0;
    bool pendingClose = false;
};

static void ClearImGuiNav(ImGuiIO& io) {
    io.AddKeyEvent(ImGuiKey_UpArrow, false);
    io.AddKeyEvent(ImGuiKey_DownArrow, false);
    io.AddKeyEvent(ImGuiKey_LeftArrow, false);
    io.AddKeyEvent(ImGuiKey_RightArrow, false);
    io.AddKeyEvent(ImGuiKey_Enter, false);
    io.AddKeyEvent(ImGuiKey_Space, false);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, false);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, false);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, false);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
}

} // namespace

struct VrMenu::Impl {
    std::mutex mtx;
    VrConfig cfg;
    VrMenuCallbacks cbs;
    VrLiveMetrics metrics{};
    XrHostStats xrStats{};

    std::atomic<bool> open{false};
    int tab = 0;
    bool needFocus = true;
    bool sliderFocusedPrev = false;

    // Input polling state (main thread)
    DWORD bothSticksStart = 0;
    bool bothSticksTriggered = false;
    bool prevToggleKey = false;
    bool prevEscKey = false;
    bool prevTabPrevKey = false;
    bool prevTabNextKey = false;
    WORD prevButtons = 0;

    // Step auto-repeat state for ONESTEP sliders
    int   heldStepDir = 0;
    DWORD stepHoldStart = 0;
    DWORD stepLastFire = 0;

    InputSnapshot inputSnap{};

    std::string flashMsg;
    DWORD flashUntil = 0;

    // ImGui D3D11 context (owned exclusively by XR worker thread)
    ImGuiContext* imguiCtx = nullptr;
    ID3D11Device* imguiDev = nullptr;

    void SetFlashLocked(const char* msg, DWORD ms = 2200) {
        flashMsg = msg ? msg : "";
        flashUntil = GetTickCount() + ms;
    }

    void SetOpenLocked(bool want) {
        bool was = open.exchange(want);
        if (was != want) {
            rlog::Write("MENU %s", want ? "opened" : "closed");
            if (want) {
                needFocus = true;
                sliderFocusedPrev = false;
                inputSnap = InputSnapshot{};
            } else {
                if (cbs.onSaveConfig) cbs.onSaveConfig();
            }
            if (cbs.onMenuOpenChanged) cbs.onMenuOpenChanged(want);
        }
    }

    void EnsureImGui(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
        if (imguiCtx && imguiDev == dev) return;
        if (imguiCtx) {
            ImGui::SetCurrentContext(imguiCtx);
            ImGui_ImplDX11_Shutdown();
            ImGui::DestroyContext(imguiCtx);
            imguiCtx = nullptr;
        }
        IMGUI_CHECKVERSION();
        imguiCtx = ImGui::CreateContext();
        ImGui::SetCurrentContext(imguiCtx);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        nrtw::panel_look::style(io, &StepFloatSlider, &StepIntSlider);
        ImGui_ImplDX11_Init(dev, ctx);
        imguiDev = dev;
    }
};

void VrMenu::Init(const VrConfig& cfg, VrMenuCallbacks cbs) {
    if (!m_impl) m_impl = new Impl();
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    m_impl->cfg = cfg;
    m_impl->cbs = std::move(cbs);
}

void VrMenu::Shutdown() {
    if (!m_impl) return;
    if (m_impl->imguiCtx) {
        ImGui::SetCurrentContext(m_impl->imguiCtx);
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext(m_impl->imguiCtx);
        m_impl->imguiCtx = nullptr;
    }
    delete m_impl;
    m_impl = nullptr;
}

void VrMenu::SetRawXInputFn(void* fn) {
    g_rawXInputOverride = (fn_XInputGetState)fn;
}

bool VrMenu::IsOpen() const {
    return m_impl && m_impl->open.load();
}

void VrMenu::SetOpen(bool open) {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    m_impl->SetOpenLocked(open);
}

void VrMenu::SetTab(int tab) {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    int clamped = std::clamp(tab, 0, TabCount(m_impl->cfg) - 1);
    if (clamped != m_impl->tab) {
        m_impl->tab = clamped;
        m_impl->needFocus = true;
    }
}

void VrMenu::UpdateConfig(const VrConfig& cfg) {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    m_impl->cfg = cfg;
}

void VrMenu::UpdateMetrics(const VrLiveMetrics& metrics, const XrHostStats& xrStats) {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    m_impl->metrics = metrics;
    m_impl->xrStats = xrStats;
}

bool VrMenu::PollInput(bool forceToggle) {
    if (!m_impl) return false;
    std::lock_guard<std::mutex> lk(m_impl->mtx);
    DWORD now = GetTickCount();

    // Keyboard toggle (Insert or F10)
    const bool toggleKey = ((GetAsyncKeyState(VK_INSERT) & 0x8000) != 0) ||
                           ((GetAsyncKeyState(VK_F10) & 0x8000) != 0);
    bool toggleReq = forceToggle || (toggleKey && !m_impl->prevToggleKey);
    m_impl->prevToggleKey = toggleKey;

    // Poll XInput (all 4 slots)
    WORD padButtons = 0;
    float lx = 0.0f, ly = 0.0f;
    if (auto fn = GetXInputFn()) {
        for (DWORD i = 0; i < 4; i++) {
            XINPUT_STATE st{};
            if (fn(i, &st) == ERROR_SUCCESS) {
                padButtons |= st.Gamepad.wButtons;
                const float slx = st.Gamepad.sThumbLX / 32768.0f;
                const float sly = st.Gamepad.sThumbLY / 32768.0f;
                if (fabsf(slx) > fabsf(lx)) lx = slx;
                if (fabsf(sly) > fabsf(ly)) ly = sly;
            }
        }
    }

    // Hold L3 + R3 for 0.5 s to toggle VR panel
    const bool bothSticks = (padButtons & (XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB)) ==
                            (XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB);
    if (bothSticks) {
        if (m_impl->bothSticksStart == 0) m_impl->bothSticksStart = now;
        if (!m_impl->bothSticksTriggered && (now - m_impl->bothSticksStart >= 500)) {
            m_impl->bothSticksTriggered = true;
            toggleReq = true;
        }
    } else {
        m_impl->bothSticksStart = 0;
        m_impl->bothSticksTriggered = false;
    }

    if (toggleReq) {
        m_impl->SetOpenLocked(!m_impl->open.load());
    }

    const bool isOpen = m_impl->open.load();
    const WORD rising = (WORD)(padButtons & ~m_impl->prevButtons);
    m_impl->prevButtons = padButtons;

    if (!isOpen) {
        m_impl->heldStepDir = 0;
        return false;
    }

    // Tab switching: LB/RB or Q/E or PageUp/PageDown
    const bool kPrevTab = ((GetAsyncKeyState('Q') & 0x8000) != 0) || ((GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0);
    const bool kNextTab = ((GetAsyncKeyState('E') & 0x8000) != 0) || ((GetAsyncKeyState(VK_NEXT) & 0x8000) != 0);
    if ((rising & XINPUT_GAMEPAD_LEFT_SHOULDER) || (kPrevTab && !m_impl->prevTabPrevKey)) {
        m_impl->inputSnap.pendingTabDelta -= 1;
    }
    if ((rising & XINPUT_GAMEPAD_RIGHT_SHOULDER) || (kNextTab && !m_impl->prevTabNextKey)) {
        m_impl->inputSnap.pendingTabDelta += 1;
    }
    m_impl->prevTabPrevKey = kPrevTab;
    m_impl->prevTabNextKey = kNextTab;

    // Close: B / Back / Escape
    const bool escKey = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if ((rising & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) || (escKey && !m_impl->prevEscKey)) {
        m_impl->inputSnap.pendingClose = true;
    }
    m_impl->prevEscKey = escKey;

    // Discrete navigation (map Left Stick past wide 0.55 deadzone onto D-pad, never raw LStick!)
    const bool kUp    = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
    const bool kDown  = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
    const bool kLeft  = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
    const bool kRight = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
    const bool kAcc   = ((GetAsyncKeyState(VK_RETURN) & 0x8000) != 0) || ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0);

    const bool up    = ((padButtons & XINPUT_GAMEPAD_DPAD_UP) != 0)    || (ly >  0.55f) || kUp;
    const bool down  = ((padButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0)  || (ly < -0.55f) || kDown;
    const bool left  = ((padButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0)  || (lx < -0.55f) || kLeft;
    const bool right = ((padButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0) || (lx >  0.55f) || kRight;
    const bool acc   = ((padButtons & XINPUT_GAMEPAD_A) != 0) || kAcc;

    m_impl->inputSnap.up     = up;
    m_impl->inputSnap.down   = down;
    m_impl->inputSnap.left   = left;
    m_impl->inputSnap.right  = right;
    m_impl->inputSnap.accept = acc;
    m_impl->inputSnap.back   = ((padButtons & XINPUT_GAMEPAD_B) != 0) || escKey;

    // Generate crisp ONESTEP ticks for sliders (immediate on press, then repeat after 280 ms every 85 ms)
    const int curDir = left ? -1 : (right ? 1 : 0);
    if (curDir == 0) {
        m_impl->heldStepDir = 0;
    } else if (curDir != m_impl->heldStepDir) {
        m_impl->heldStepDir = curDir;
        m_impl->stepHoldStart = now;
        m_impl->stepLastFire = now;
        m_impl->inputSnap.pendingStepDir += curDir;
    } else if ((now - m_impl->stepHoldStart) >= 280 && (now - m_impl->stepLastFire) >= 85) {
        m_impl->stepLastFire = now;
        m_impl->inputSnap.pendingStepDir += curDir;
    }

    return m_impl->open.load();
}

void VrMenu::DrawD3D11(ID3D11Device* dev, ID3D11DeviceContext* ctx, int w, int h, bool& outVisible) {
    if (!m_impl || !m_impl->open.load()) {
        outVisible = false;
        return;
    }
    outVisible = true;

    VrConfig c;
    VrLiveMetrics met;
    XrHostStats xs;
    VrMenuCallbacks cbs;
    InputSnapshot snap{};
    int tab = 0;
    bool needFocus = false;
    std::string flash;
    {
        std::lock_guard<std::mutex> lk(m_impl->mtx);
        c = m_impl->cfg;
        met = m_impl->metrics;
        xs = m_impl->xrStats;
        cbs = m_impl->cbs;
        snap = m_impl->inputSnap;
        m_impl->inputSnap.pendingTabDelta = 0;
        m_impl->inputSnap.pendingStepDir = 0;
        m_impl->inputSnap.pendingClose = false;
        if (snap.pendingClose) {
            m_impl->SetOpenLocked(false);
            outVisible = false;
            return;
        }
        if (snap.pendingTabDelta != 0) {
            const int n = TabCount(m_impl->cfg);
            m_impl->tab = ((m_impl->tab + snap.pendingTabDelta) % n + n) % n;
            m_impl->needFocus = true;
        }
        tab = m_impl->tab;
        needFocus = m_impl->needFocus;
        m_impl->needFocus = false;
        if (GetTickCount() < m_impl->flashUntil) flash = m_impl->flashMsg;
    }

    m_impl->EnsureImGui(dev, ctx);
    ImGui::SetCurrentContext(m_impl->imguiCtx);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DeltaTime = 1.0f / 90.0f;

    // Feed discrete navigation events safely on the XR thread (mute Left/Right when a slider owns focus!)
    const bool muteLR = m_impl->sliderFocusedPrev;
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp,    snap.up);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown,  snap.down);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft,  muteLR ? false : snap.left);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, muteLR ? false : snap.right);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown,  snap.accept);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, snap.back);

    g_stepDirThisFrame = (snap.pendingStepDir > 0) ? 1 : (snap.pendingStepDir < 0 ? -1 : 0);
    g_sliderFocusedThisFrame = false;

    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();

    namespace th = nrtw::panel_look;

    // Status chips in the top-right header (shared layout)
    char fpsChip[32];
    std::snprintf(fpsChip, sizeof(fpsChip), "%.0f FPS", met.fps > 0.1f ? met.fps : 0.0f);
    const bool vrOn = (xs.state == 2);
    const th::Chip chips[3] = {
        { vrOn ? "HEADSET ON" : "HEADSET OFF", vrOn },
        { (xs.activeLayerMode == 0) ? "FLOATING" : "STEADY", vrOn },
        { fpsChip, vrOn && met.fps > 1.0f }
    };

    bool tabChanged = false;
    th::begin("ISOLA SACRA  //  A WINDOW ONTO THE ISLAND", "NO REST FOR THE WICKED VR",
              chips, 3, kTabs, TabCount(c), kQuietFrom, tab, tabChanged, NowSeconds());

    auto focusFirst = [&]() {
        if (needFocus) { th::request_focus(); needFocus = false; }
    };

    bool cfgChanged = false, reqRecenter = false, reqSave = false, reqEyeCheck = false, reqShot = false, reqClose = false;
    const char* newFlash = nullptr;
    std::string status = cbs.statusLine ? cbs.statusLine() : std::string();

    const float cw = th::card_w(), ch = th::card_h();
    switch (tab) {
    case 0: { // STAGE
        th::begin_card(cw, ch, "I  //  THE STAGE", "STAGE",
                       "The island is shown through a window floating in front of you. Lean and the world moves like a real diorama.");
        focusFirst();
        struct Look { float w, d, scale; }; static const Look looks[3] = { { 1.60f, 1.40f, 0.60f }, { 3.50f, 3.00f, 1.00f }, { 6.00f, 4.00f, 1.40f } };
        int look = -1;
        for (int i = 0; i < 3; i++) if (std::fabs(c.stageWidth - looks[i].w) < 0.006f && std::fabs(c.stageDistance - looks[i].d) < 0.006f && std::fabs(c.worldScale - looks[i].scale) < 0.006f) look = i;
        const char* lNames[3] = { "Tabletop", "Window", "Cinema" };
        const char* lSubs[3]  = { "A small model, close to you", "How the mod starts", "Fills most of your view" };
        if (th::choice_row("s_look", "Quick set-up", "Sets distance, size and world scale together. Fine-tune them below.", lNames, lSubs, 3, &look) && look >= 0) {
            c.stageWidth = looks[look].w; c.stageDistance = looks[look].d; c.worldScale = looks[look].scale; cfgChanged = true;
        }
        int distCm = (int)std::round(c.stageDistance * 100.0f);
        if (th::slider_row("s_dist", "Stage distance", "How far away the window floats. Closer fills more of your view.", &distCm, 80, 600, "%d cm")) {
            c.stageDistance = distCm * 0.01f; cfgChanged = true;
        }
        int widthCm = (int)std::round(c.stageWidth * 100.0f);
        if (th::slider_row("s_width", "Stage size", "How wide the window is. Bigger fills more of your view.", &widthCm, 100, 600, "%d cm")) {
            c.stageWidth = widthCm * 0.01f; cfgChanged = true;
        }
        int hgtCm = (int)std::round(c.stageHeight * 100.0f);
        if (th::slider_row("s_hgt", "Stage height", "Moves the window up or down. Handy when you lie back.", &hgtCm, -150, 150, "%+d cm")) {
            c.stageHeight = hgtCm * 0.01f; cfgChanged = true;
        }
        int wsPct = (int)std::round(c.worldScale * 100.0f);
        if (th::slider_row("s_scale", "World scale", "Size and depth together. Lower = a small model close to the window. Higher = a big world, further behind it.", &wsPct, 50, 300, "%d %%")) {
            c.worldScale = wsPct * 0.01f; cfgChanged = true;
        }
        if (th::button_row("s_rec", "Re-centre the stage", "Look straight ahead, then press. Your headset's own recenter does the same.", "RE-CENTRE")) {
            reqRecenter = true; newFlash = "STAGE RE-CENTRED";
        }
        th::group("CAMERA");
        int camPct = (int)std::round(c.cameraDist * 100.0f);
        if (th::slider_row("s_cam", "Camera distance", "How far the game's camera stays from your character. Lower = closer. It moves once you close this panel.", &camPct, 60, 160, "%d %%")) {
            c.cameraDist = camPct * 0.01f; cfgChanged = true;
        }
        int shPct = (int)std::round(c.cameraShake * 100.0f);
        if (th::slider_row("s_shake", "Camera shake", "Shaking on hits and explosions. 100% = the game's own. 0% is calmest in a headset.", &shPct, 0, 100, "%d %%")) {
            c.cameraShake = shPct * 0.01f; cfgChanged = true;
        }
        break;
    }
    case 1: { // PICTURE
        th::begin_card(cw, ch, "II  //  THE PICTURE", "PICTURE", "Sharpness, colour, the game's effects, and what surrounds the stage.");
        focusFirst();
        char num[120];
        int resPct = (int)std::round(c.resScale * 100.0f);
        if (th::slider_row("p_res", "Resolution", "100% matches your headset's sharpness across the stage. Lower runs faster.", &resPct, 50, 200, "%d %%")) {
            c.resScale = resPct * 0.01f; cfgChanged = true;
        }
        const char* uNames[5] = { "As in game", "Full", "Quality", "Balanced", "Fast" };
        const char* uSubs[5]  = { "Game's setting", "Sharpest", "About 2/3", "Under 60 %", "Half" };
        if (th::choice_row("p_up", "Drawn size", "The game draws a smaller picture and DLSS enlarges it. Full draws every pixel: sharpest, but costs the most frame rate.", uNames, uSubs, 5, &c.upscale)) cfgChanged = true;
        if (met.stageW > 0) std::snprintf(num, sizeof(num), "%d x %d", met.stageW, met.stageH); else std::snprintf(num, sizeof(num), "-");
        th::info_row("Each eye's picture", num);
        if (met.drawW > 0 && met.stageW > 0) std::snprintf(num, sizeof(num), met.drawW * 100 >= met.stageW * 97 ? "%d x %d  (full size)" : "%d x %d  (%d %%, then enlarged)", met.drawW, met.drawH, (int)std::round(met.drawW * 100.0f / met.stageW));
        else std::snprintf(num, sizeof(num), "-");
        th::info_row("Drawn by the game at", num);
        std::snprintf(num, sizeof(num), "%.0f per second", met.fps);
        th::info_row("New pictures", num);
        std::snprintf(num, sizeof(num), "%.0f per second", met.sent);
        th::info_row("Sent to the headset", num);
        if (th::toggle_row("p_rep", "Repeat pictures", "Off: only new pictures are sent, so Virtual Desktop shows the real rate. On: the last one fills the gaps, so it shows about 90.", &c.repeatPictures)) cfgChanged = true;
        const char* wNames[2] = { "Both eyes drawn", "Stereo Rebuild" };
        const char* wSubs[2]  = { "Most exact", "Faster" };
        if (th::choice_row("p_way", "3D picture", "Stereo Rebuild draws one eye per picture and makes the other from it. Edges of things close to you can shimmer slightly.", wNames, wSubs, 2, &c.stereoWay)) cfgChanged = true;
        if (c.stereoWay == 1) th::info_row("Right now", met.stereo.empty() ? "-" : met.stereo.c_str());
        int sharpPct = (int)std::round(c.sharpen * 100.0f);
        if (th::slider_row("p_sharp", "Sharpen", "Crisper edges. Too high looks harsh. 0% turns it off.", &sharpPct, 0, 100, "%d %%")) {
            c.sharpen = sharpPct * 0.01f; cfgChanged = true;
        }
        const char* rNames[2] = { "Full", "Half" };
        const char* rSubs[2]  = { "As fast as your PC can", "Only if you want it calmer" };
        int rate = c.halfRate ? 1 : 0;
        if (th::choice_row("p_rate", "Frame rate", "Full never holds the game back. Half makes one new picture for every two headset refreshes.", rNames, rSubs, 2, &rate)) { c.halfRate = rate == 1; cfgChanged = true; }
        th::group("COLOUR");
        int bPct = (int)std::round(c.brightness * 100.0f), cPct = (int)std::round(c.contrast * 100.0f), sPct = (int)std::round(c.colour * 100.0f);
        if (th::slider_row("p_bri", "Brightness", "100% = unchanged. The HUD keeps its own brightness.", &bPct, 50, 150, "%d %%")) { c.brightness = bPct * 0.01f; cfgChanged = true; }
        if (th::slider_row("p_con", "Contrast", "Higher = deeper darks and brighter lights.", &cPct, 50, 150, "%d %%")) { c.contrast = cPct * 0.01f; cfgChanged = true; }
        if (th::slider_row("p_col", "Colour strength", "0% = black and white. Higher = richer colours.", &sPct, 0, 200, "%d %%")) { c.colour = sPct * 0.01f; cfgChanged = true; }
        th::group("GAME EFFECTS");
        if (th::toggle_row("p_blur", "Motion blur", "Smears the picture when the camera moves. Best off in a headset.", &c.motionBlur)) cfgChanged = true;
        if (th::toggle_row("p_dof", "Background blur", "Softens things that are far from the game's focus.", &c.depthBlur)) cfgChanged = true;
        if (th::toggle_row("p_refl", "Reflections", "Mirror images on water and wet ground. Off can run faster.", &c.reflections)) cfgChanged = true;
        if (th::toggle_row("p_fog", "Light shafts and fog", "Glowing mist and sun rays. Off can run faster but looks flatter.", &c.fogLight)) cfgChanged = true;
        if (th::toggle_row("p_bnc", "Bounced light", "Light that colours nearby walls and ground. Off can run faster.", &c.bounceLight)) cfgChanged = true;
        th::note("ON means: as set in the game's own menu. These only apply in VR and never change your saved game settings.");
        th::group("AROUND THE STAGE");
        const char* pNames[3] = { "Auto", "Steady", "Floating" };
        const char* pSubs[3]  = { "Steady on Virtual Desktop", "Holds still when you turn", "Can look a bit sharper" };
        if (th::choice_row("p_mode", "Picture", "Steady draws the stage inside each eye's view and holds still under Virtual Desktop.", pNames, pSubs, 3, &c.pictureMode)) cfgChanged = true;
        const char* sNames[3] = { "Black", "Green", "Room" };
        const char* sSubs[3]  = { "Dark room", "Virtual Desktop passthrough", "Headset shows your room" };
        if (th::choice_row("p_sur", "Surround", "What you see around the window.", sNames, sSubs, 3, &c.surround)) cfgChanged = true;
        const char* mNames[3] = { "Off", "Left eye", "Full game" };
        const char* mSubs[3]  = { "Fastest", "Cheap copy", "Costs frame rate" };
        if (th::choice_row("p_mir", "PC monitor", "What the game window on your PC monitor shows while you play in VR.", mNames, mSubs, 3, &c.mirror)) cfgChanged = true;
        break;
    }
    case 2: { // HUD
        th::begin_card(cw, ch, "III  //  THE HUD", "HUD", "The game's health, skills, prompts and markers.");
        focusFirst();
        const char* hNames[2] = { "Shown", "Hidden" };
        const char* hSubs[2]  = { "At the window", "No HUD" };
        int hudSel = (c.hudMode == 2) ? 1 : 0;
        if (th::choice_row("h_mode", "HUD", "The game's health, skills and messages. Menus and the map always show.", hNames, hSubs, 2, &hudSel)) {
            c.hudMode = hudSel == 1 ? 2 : 1; cfgChanged = true;
        }
        int hudPct = (int)std::round(c.hudScale * 100.0f);
        if (th::slider_row("h_size", "HUD size", "How big the HUD is. Everything stays in its own corner. 100% = the game's full size.", &hudPct, 30, 100, "%d %%")) {
            c.hudScale = hudPct * 0.01f; cfgChanged = true;
        }
        const char* wNames[2] = { "On objects", "On the window" };
        const char* wSubs[2]  = { "As deep as the thing itself", "All at one depth" };
        int wSel = c.hudWorld ? 0 : 1;
        if (th::choice_row("h_world", "Prompts and markers", "Pick-up prompts, your stamina wheel, enemy health bars and markers: where they float.", wNames, wSubs, 2, &wSel)) {
            c.hudWorld = wSel == 0 ? 1 : 0; cfgChanged = true;
        }
        const char* gNames[2] = { "In 3D", "Flat" };
        const char* gSubs[2]  = { "The menu floats at the window", "As before" };
        int gSel = c.menuWorld3D ? 0 : 1;
        if (th::choice_row("h_menu", "World behind menus", "While the inventory, the map or another menu is open.", gNames, gSubs, 2, &gSel)) {
            c.menuWorld3D = gSel == 0; cfgChanged = true;
        }
        int hudFwd = (int)std::round(c.hudForward * 100.0f);
        if (th::slider_row("h_fwd", "HUD distance", "How far the HUD floats in front of the window.", &hudFwd, 0, 120, "%d cm")) {
            c.hudForward = hudFwd * 0.01f; cfgChanged = true;
        }
        int hudUp = (int)std::round(c.hudHeight * 100.0f);
        if (th::slider_row("h_up", "HUD height", "Moves the HUD up or down.", &hudUp, -100, 100, "%+d cm")) {
            c.hudHeight = hudUp * 0.01f; cfgChanged = true;
        }
        break;
    }
    case 3: { // MENU
        th::begin_card(cw, ch, "IV  //  THIS PANEL", "MENU", "Size and place of this panel, and your saved settings.");
        focusFirst();
        int mSizePct = (int)std::round(c.menuSize * 100.0f);
        if (th::slider_row("m_size", "Panel size", "How big this panel is.", &mSizePct, 60, 180, "%d %%")) { c.menuSize = mSizePct * 0.01f; cfgChanged = true; }
        int mDistCm = (int)std::round(c.menuDistance * 100.0f);
        if (th::slider_row("m_dist", "Panel distance", "How far away this panel floats. It opens where you are facing.", &mDistCm, 50, 300, "%d cm")) { c.menuDistance = mDistCm * 0.01f; cfgChanged = true; }
        int mHeightCm = (int)std::round(c.menuHeight * 100.0f);
        if (th::slider_row("m_hgt", "Panel height", "Moves this panel up or down from the game window's height.", &mHeightCm, -50, 50, "%+d cm")) { c.menuHeight = mHeightCm * 0.01f; cfgChanged = true; }
        th::group("SETTINGS");
        if (th::button_row("m_save", "Save settings now", "Settings also save when you close this panel.", "SAVE")) { reqSave = true; newFlash = "SETTINGS SAVED"; }
        if (th::button_row("m_rst", "Reset to defaults", "Puts every setting back to how the mod shipped.", "RESET")) { c.ResetDefaults(); cfgChanged = true; newFlash = "DEFAULTS RESTORED"; }
        if (th::button_row("m_cls", "Close this panel", "Back to the island. The game was paused while this was open.", "CLOSE")) reqClose = true;
        break;
    }
    default: { // TESTS
        th::begin_card(cw, ch, "V  //  TESTS", "TESTS", "These save pictures and numbers for checking problems.");
        focusFirst();
        if (th::button_row("t_eye", "Same-picture check", "Draws both eyes from one spot and saves them. Any difference = a fault.", "RUN")) { reqEyeCheck = true; newFlash = "CHECK RUNNING"; }
        if (th::button_row("t_shot", "Save headset pictures", "Saves what each eye sees into NrtwVR\\captures.", "SAVE")) { reqShot = true; newFlash = "PICTURES SAVED"; }
        if (cbs.onTest && cbs.testValue) {
            th::group("SMOOTH MOTION");
            if (th::button_row("t_run", "Timed motion test", "Press, close this panel, then keep running about for 105 seconds. It changes by itself and puts everything back.", "START")) { cbs.onTest(0, 1); newFlash = "CLOSE THE PANEL AND RUN"; }
            const char* aN[3] = { "New", "Last build", "Game's own" }; const char* aS[3] = { "Even at any rate", "Catches up, then jumps", "No smoothing" }; int v = cbs.testValue(1);
            if (th::choice_row("t_way", "Motion", "How movement is kept even.", aN, aS, 3, &v)) cbs.onTest(1, v);
            const char* fN[2] = { "Finished only", "As before" }; const char* fS[2] = { "Never shows an older picture", "Can jump back when it is slow" }; v = cbs.testValue(4);
            if (th::choice_row("t_done", "Pictures", "Waits until the graphics card has finished a picture before showing it.", fN, fS, 2, &v)) cbs.onTest(4, v);
            const char* cN[3] = { "All cores", "Big cache", "Big cache, one each" }; const char* cS[3] = { "Windows decides", "Faster half of the processor", "One job per core" }; v = cbs.testValue(3);
            if (th::choice_row("t_cpu", "Processor", "Which cores the game prefers. Only until you close the game.", cN, cS, 3, &v)) cbs.onTest(3, v);
        }
        if (cbs.onTest && cbs.testValue) {
            th::group("HUD");
            const char* mN[2] = { "Fixed", "As before" }; const char* mS[2] = { "Stays after menus", "Could vanish after menus" }; int v = cbs.testValue(11);
            if (th::choice_row("t_mask", "HUD drawing", "Sends the HUD to the picture it belongs to.", mN, mS, 2, &v)) cbs.onTest(11, v);
            const char* sN[2] = { "Solid", "As painted" }; const char* sS[2] = { "Normal", "For comparing" }; v = cbs.testValue(13);
            if (th::choice_row("t_solid", "3D characters in menus", "Keeps the world from showing through your character in the inventory.", sN, sS, 2, &v)) cbs.onTest(13, v);
            const char* lN[2] = { "Straight in", "As before" }; const char* lS[2] = { "Stays until the world is ready", "Can flash the world" }; v = cbs.testValue(21);
            if (th::choice_row("t_load", "Loading screen", "What you see between the loading screen and the game.", lN, lS, 2, &v)) cbs.onTest(21, v);
            if (th::button_row("t_hud", "Save the HUD", "Saves the HUD layer by itself into NrtwVR\\captures.", "SAVE")) { cbs.onTest(12, 1); newFlash = "HUD SAVED"; }
        }
        if (cbs.onTest && cbs.testValue && c.stereoWay == 1) {
            th::group("STEREO REBUILD");
            if (th::button_row("t_rchk", "Compare with the real eye", "Draws both eyes once, and saves the rebuilt one, the real one and the difference.", "RUN")) { cbs.onTest(9, 1); newFlash = "COMPARISON SAVED"; }
            const char* oN[3] = { "Take turns", "Left eye", "Right eye" }; const char* oS[3] = { "Normal", "Always drawn", "Always drawn" }; int v = cbs.testValue(5);
            if (th::choice_row("t_role", "Eye the game draws", "Taking turns gives each eye real pictures to fill gaps from.", oN, oS, 3, &v)) cbs.onTest(5, v);
            const char* hN[2] = { "On", "Off" }; const char* hS[2] = { "Normal", "For comparing" }; v = cbs.testValue(6);
            if (th::choice_row("t_hist", "Fill gaps from the last picture", "Off: gaps are filled from what is beside them.", hN, hS, 2, &v)) cbs.onTest(6, v);
            v = cbs.testValue(7);
            if (th::choice_row("t_obj", "Follow moving things", "Off: people and creatures may leave a faint trail.", hN, hS, 2, &v)) cbs.onTest(7, v);
            v = cbs.testValue(10);
            if (th::choice_row("t_nud", "Full smoothing pattern per eye", "Off: fine detail may shimmer more.", hN, hS, 2, &v)) cbs.onTest(10, v);
            const char* dN[3] = { "Off", "Colour the gaps", "Grey rebuilt eye" }; const char* dS[3] = { "Normal", "Blue old, orange invented", "Shows which eye is made" }; v = cbs.testValue(8);
            if (th::choice_row("t_tint", "Show the rebuild", "Colours what was not drawn this time.", dN, dS, 3, &v)) cbs.onTest(8, v);
        }
        th::group("RIGHT NOW");
        char buf[200];
        th::info_row("Mod", status.empty() ? "running" : status.c_str());
        std::snprintf(buf, sizeof(buf), "%s  (%dx%d per eye, %.0f Hz)", xs.systemName.empty() ? "no headset yet" : xs.systemName.c_str(),
                      xs.recW, xs.recH, xs.periodMs > 0.1f ? 1000.0f / xs.periodMs : 0.0f);
        th::info_row("Headset", buf);
        std::snprintf(buf, sizeof(buf), "%s  |  %s", xs.runtimeName.empty() ? "-" : xs.runtimeName.c_str(), xs.activeLayerMode == 0 ? "Floating" : "Steady");
        th::info_row("VR software", buf);
        std::snprintf(buf, sizeof(buf), "%dx%d", met.stageW, met.stageH);
        th::info_row("Eye picture", buf);
        std::snprintf(buf, sizeof(buf), "%.1f pairs/s  |  %.2f ms  |  game speed %.2fx", met.fps, met.eyeCpuMs, met.gameSpeed);
        th::info_row("Speed", buf);
        std::snprintf(buf, sizeof(buf), "%.1f m in front of the camera", met.focusDist);
        th::info_row("Window depth", buf);
        std::snprintf(buf, sizeof(buf), "%llu sent  |  %llu repeated", (unsigned long long)xs.submittedPairs, (unsigned long long)xs.repeatedPairs);
        th::info_row("Headset frames", buf);
        break;
    }
    }
    th::end(newFlash ? newFlash : flash.c_str());

    m_impl->sliderFocusedPrev = g_sliderFocusedThisFrame;

    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    // Commit any changes / actions back to shared state
    if (tabChanged || cfgChanged || newFlash || reqClose) {
        std::lock_guard<std::mutex> lk(m_impl->mtx);
        if (tabChanged) {
            m_impl->tab = tab;
            m_impl->needFocus = true;
        }
        if (cfgChanged) m_impl->cfg = c;
        if (newFlash) m_impl->SetFlashLocked(newFlash);
        if (reqClose) {
            ClearImGuiNav(io);
            m_impl->SetOpenLocked(false);
        }
    }
    if (cfgChanged && cbs.onConfigChanged) cbs.onConfigChanged(c);
    if (reqRecenter && cbs.onRecenter) cbs.onRecenter();
    if (reqSave && cbs.onSaveConfig) cbs.onSaveConfig();
    if (reqEyeCheck && cbs.onRunEyeCheck) cbs.onRunEyeCheck();
    if (reqShot && cbs.onSaveStereoShot) cbs.onSaveStereoShot();
}
