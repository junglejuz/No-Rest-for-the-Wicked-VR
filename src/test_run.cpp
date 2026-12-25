// Copied from acvalhallavr/src/test_run.cpp (2026-12-23), gated by the environment variable NRTWVR_SIM.
// ACVVR BUILD 4 - fake-headset test-run mode. See test_run.hpp. Source: nioh3vr2/src/hooks.cpp (2026-12-09, JJ: "locking the mouse
// and I can't use it"; clicks in other windows reached the game) - the same hooks, gated by NRTWVR_SIM=1.
// Valhalla's own input imports (ACValhalla.exe VMProtect import table, read 2026-12-22): user32 ClipCursor, SetCursorPos, ShowCursor,
// GetCursorPos, GetAsyncKeyState, RegisterRawInputDevices, GetRawInputData, GetRawInputDeviceList; dinput8.dll is named in .xtext.
#include "test_run.hpp"
#include "log.h"

#include <MinHook.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

namespace nrtw::testrun {
namespace {
bool g_on = false;
std::atomic<bool> g_keys{false};   // `testrun keys on`: the agent drives a menu with keys/mouse (window in front) - pass-through
std::atomic<int> g_noteBudget{16};
std::atomic<unsigned> g_notes{0};
HWND g_wnd = nullptr;
WNDPROC g_origProc = nullptr;
bool g_procUnicode = true;
char g_status[256] = "test run OFF (no NRTWVR_SIM)";

void note(const char* what) {
    ++g_notes;
    // RUN 2 fix: never let the budget wrap (the game called ShowCursor ~2^31 times in 2 min and the counter came round to positive)
    if (g_noteBudget.load() > 0 && g_noteBudget.fetch_sub(1) > 0) rlog::Write("[testrun] %s ignored (test run: JJ's mouse and keyboard stay his)", what);
}

// ---- originals ----
using ClipCursor_t = BOOL(WINAPI*)(const RECT*);
using SetCursorPos_t = BOOL(WINAPI*)(int, int);
using GetCursorPos_t = BOOL(WINAPI*)(LPPOINT);
using ShowCursor_t = int(WINAPI*)(BOOL);
using SetCapture_t = HWND(WINAPI*)(HWND);
using RegRaw_t = BOOL(WINAPI*)(PCRAWINPUTDEVICE, UINT, UINT);
using GetRawData_t = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using Key_t = SHORT(WINAPI*)(int);
using KbState_t = BOOL(WINAPI*)(PBYTE);
using Wnd_t = HWND(WINAPI*)();
using SetFg_t = BOOL(WINAPI*)(HWND);
ClipCursor_t o_ClipCursor = nullptr; SetCursorPos_t o_SetCursorPos = nullptr; GetCursorPos_t o_GetCursorPos = nullptr, o_GetPhys = nullptr;
ShowCursor_t o_ShowCursor = nullptr; SetCapture_t o_SetCapture = nullptr; RegRaw_t o_RegRaw = nullptr; GetRawData_t o_GetRawData = nullptr;
Key_t o_GetAsyncKeyState = nullptr, o_GetKeyState = nullptr; KbState_t o_GetKeyboardState = nullptr;
Wnd_t o_GetForegroundWindow = nullptr, o_GetActiveWindow = nullptr, o_GetFocus = nullptr; SetFg_t o_SetForegroundWindow = nullptr;

BOOL WINAPI H_ClipCursor(const RECT* r) { if (r) note("cursor clip"); return o_ClipCursor(nullptr); }
// pretend cursor: the game re-centres the cursor each frame and reads the offset as mouse look - it must read back its own position
std::atomic<bool> g_virtSet{false}; std::atomic<int> g_virtX{0}, g_virtY{0};
BOOL WINAPI H_SetCursorPos(int x, int y) { note("cursor move"); g_virtX = x; g_virtY = y; g_virtSet = true; return TRUE; }
BOOL virt_pos(GetCursorPos_t orig, LPPOINT p) {
    // RUN 2 fix: `testrun keys on` must also let the game read the REAL cursor - the main menu has no pad/key highlight, only
    // mouse hover (RUN 1); with the pretend cursor the agent could not select Continue. SetCursorPos stays pretend (no yanking).
    if (!p || g_keys.load()) return orig(p);
    if (!g_virtSet) {
        RECT rc{};
        if (g_wnd && GetClientRect(g_wnd, &rc)) { POINT c{rc.right / 2, rc.bottom / 2}; ClientToScreen(g_wnd, &c); g_virtX = c.x; g_virtY = c.y; g_virtSet = true; }
        else return orig(p);
    }
    p->x = g_virtX; p->y = g_virtY;
    return TRUE;
}
BOOL WINAPI H_GetCursorPos(LPPOINT p) { return virt_pos(o_GetCursorPos, p); }
BOOL WINAPI H_GetPhys(LPPOINT p) { return virt_pos(o_GetPhys, p); }
// RUN 2 fix (LIVE sim 2026-12-22): Valhalla hides the cursor with `while (ShowCursor(FALSE) >= 0);` - returning 0 spun it forever
// (game hung at start, 1.2 GB log). Keep a pretend display count: hide/show move it like Windows does; the real cursor is untouched.
std::atomic<int> g_virtShow{0};
int WINAPI H_ShowCursor(BOOL show) { if (!show) { note("cursor hide"); return --g_virtShow; } return ++g_virtShow; }
HWND WINAPI H_SetCapture(HWND) { note("mouse capture"); return nullptr; }
BOOL WINAPI H_RegRaw(PCRAWINPUTDEVICE d, UINT n, UINT sz) {
    if (!d || n > 16 || sz != sizeof(RAWINPUTDEVICE)) return o_RegRaw(d, n, sz);
    RAWINPUTDEVICE c[16];
    std::memcpy(c, d, n * sizeof *d);
    for (UINT i = 0; i < n; ++i) if (!(c[i].dwFlags & RIDEV_REMOVE)) {
        if (c[i].dwFlags & (RIDEV_CAPTUREMOUSE | RIDEV_NOLEGACY | RIDEV_INPUTSINK | RIDEV_EXINPUTSINK | RIDEV_NOHOTKEYS)) note("raw-input capture / background flags");
        c[i].dwFlags &= ~(RIDEV_CAPTUREMOUSE | RIDEV_NOLEGACY | RIDEV_INPUTSINK | RIDEV_EXINPUTSINK | RIDEV_NOHOTKEYS);
    }
    return o_RegRaw(c, n, sz);
}
// raw keyboard / mouse packets reach the game as "nothing happened" (a pad's HID packets pass untouched)
UINT WINAPI H_GetRawData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT hdr) {
    const UINT r = o_GetRawData(h, cmd, data, size, hdr);
    if (g_keys.load()) return r;
    if (cmd == RID_INPUT && data && r != UINT(-1) && r >= sizeof(RAWINPUTHEADER)) {
        auto* ri = static_cast<RAWINPUT*>(data);
        if (ri->header.dwType == RIM_TYPEMOUSE) { std::memset(&ri->data.mouse, 0, sizeof ri->data.mouse); note("raw mouse packet"); }
        else if (ri->header.dwType == RIM_TYPEKEYBOARD) {
            ri->data.keyboard.MakeCode = KEYBOARD_OVERRUN_MAKE_CODE; ri->data.keyboard.VKey = 0xFF; ri->data.keyboard.Flags = RI_KEY_BREAK;
            ri->data.keyboard.Message = WM_KEYUP; note("raw keyboard packet");
        }
    }
    return r;
}
SHORT WINAPI H_GetAsyncKeyState(int vk) { if (g_keys.load()) return o_GetAsyncKeyState(vk); note("key / button poll"); return 0; }
SHORT WINAPI H_GetKeyState(int vk) { return g_keys.load() ? o_GetKeyState(vk) : 0; }
BOOL WINAPI H_GetKeyboardState(PBYTE k) { const BOOL r = o_GetKeyboardState(k); if (k && !g_keys.load()) { std::memset(k, 0, 256); note("keyboard state"); } return r; }
HWND WINAPI H_GetForegroundWindow() { return g_wnd ? g_wnd : o_GetForegroundWindow(); }
HWND WINAPI H_GetActiveWindow() { return g_wnd ? g_wnd : o_GetActiveWindow(); }
HWND WINAPI H_GetFocus() { return g_wnd ? g_wnd : o_GetFocus(); }
BOOL WINAPI H_SetForegroundWindow(HWND) { note("bring-to-front"); return TRUE; }

LRESULT CALLBACK focus_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ACTIVATEAPP && !w) w = TRUE;
    else if (m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) w = MAKEWPARAM(WA_ACTIVE, HIWORD(w));
    else if (m == WM_KILLFOCUS) return 0;
    else if (m == WM_NCACTIVATE && !w) w = TRUE;
    // keyboard / mouse window messages never reach the game in a test run (they are JJ's, typed into another window)
    if (!g_keys.load() && ((m >= WM_KEYFIRST && m <= WM_KEYLAST) || (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_INPUT)) {
        if (m == WM_INPUT) return g_procUnicode ? DefWindowProcW(h, m, w, l) : DefWindowProcA(h, m, w, l);
        return 0;
    }
    return g_procUnicode ? CallWindowProcW(g_origProc, h, m, w, l) : CallWindowProcA(g_origProc, h, m, w, l);
}

template <class T> void hook_api(const wchar_t* mod, const char* fn, void* det, T* orig, int& n) {
    HMODULE m = GetModuleHandleW(mod);
    if (!m) m = LoadLibraryW(mod);
    void* t = m ? reinterpret_cast<void*>(GetProcAddress(m, fn)) : nullptr;
    MH_STATUS s = t ? MH_CreateHook(t, det, reinterpret_cast<void**>(orig)) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (s == MH_OK) s = MH_EnableHook(t);
    if (s == MH_OK) ++n; else rlog::Write("[testrun] %ls!%s could NOT be hooked: %s", mod, fn, MH_StatusToString(s));
}

// ---- sound (BUILD 5, RUN 2 finding: the session mute PERSISTS) ------------------------------------------------------------------
// RUN 2 muted the game through ISimpleAudioVolume::SetMute. Windows stores that per app (HKCU ...\Audio\PolicyConfig\PropertyStore,
// keyed by the exe path), so the game stayed muted in every later launch - also plain launches (VR=0), where the stand-in never loads
// this DLL and nothing can un-mute it; the flag-file un-mute only ran on the next launch WITH the mod, and a CloseMainWindow exit
// skipped our exit lines. BUILD 5: a test run silences the game's own output instead, in-process only: every buffer the game hands to
// WASAPI (IAudioRenderClient::ReleaseBuffer - Wwise / XAudio2 all end there) is flagged AUDCLNT_BUFFERFLAGS_SILENT. Nothing is stored
// anywhere, nothing outlives the process, nothing to restore on exit. The persistent session mute is never touched by a test run.
// Every start WITH the mod and TestRun=0 clears a leftover session mute (RUN 2's) once - see unmute_thread.
using ReleaseBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, DWORD);
ReleaseBuffer_t o_ReleaseBuffer = nullptr;
std::atomic<uint64_t> g_silenced{0};
std::atomic<bool> g_sound{false};   // BUILD 27: test runs stay silent (JJ: "keep it muted"); `testrun sound on` lets the sound through
HRESULT STDMETHODCALLTYPE H_ReleaseBuffer(IAudioRenderClient* self, UINT32 frames, DWORD flags) {
    if (g_sound.load(std::memory_order_relaxed)) return o_ReleaseBuffer(self, frames, flags);
    if (frames) g_silenced.fetch_add(1, std::memory_order_relaxed);
    return o_ReleaseBuffer(self, frames, flags | AUDCLNT_BUFFERFLAGS_SILENT);
}
// The vtable function lives in AudioSes.dll (one implementation for every render client of the process): take it from a client of
// our own on the default endpoint, then hook it like any other function.
bool hook_audio_silence() {
    bool ok = false;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr; IMMDevice* dev = nullptr; IAudioClient* ac = nullptr; IAudioRenderClient* rc = nullptr; WAVEFORMATEX* wf = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac))) && SUCCEEDED(ac->GetMixFormat(&wf)) &&
        SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, wf, nullptr)) &&
        SUCCEEDED(ac->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&rc)))) {
        void* target = (*reinterpret_cast<void***>(rc))[4];   // IUnknown 0-2, GetBuffer 3, ReleaseBuffer 4
        MH_STATUS st = MH_CreateHook(target, reinterpret_cast<void*>(&H_ReleaseBuffer), reinterpret_cast<void**>(&o_ReleaseBuffer));
        if (st == MH_OK) st = MH_EnableHook(target);
        ok = st == MH_OK;
        rlog::Write("[testrun] AUDIO %s (IAudioRenderClient::ReleaseBuffer %p: %s) - in-process only, nothing stored, nothing to restore",
                ok ? "game sound silenced (`testrun sound on` lets it through)" : "could NOT silence the game sound", target, MH_StatusToString(st));
    } else {
        rlog::Write("[testrun] AUDIO could NOT reach the default audio endpoint - game sound NOT silenced");
    }
    if (wf) CoTaskMemFree(wf);
    if (rc) rc->Release(); if (ac) ac->Release(); if (dev) dev->Release(); if (en) en->Release();
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

BOOL CALLBACK find_main(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || GetParent(h) || !IsWindowVisible(h)) return TRUE;
    RECT rc{};
    if (!GetClientRect(h, &rc) || rc.right < 320 || rc.bottom < 200) return TRUE;
    *reinterpret_cast<HWND*>(lp) = h;
    return FALSE;
}
}  // namespace

void init() {
    char e[8]{}; g_on = GetEnvironmentVariableA("NRTWVR_SIM", e, sizeof e) > 0 && e[0] == '1';   // set by tools/sim.py only
    if (!g_on) return;
    // COM + an audio client of our own: on a thread of its own (init may run under the loader lock, like the BUILD 4 mute thread)
    HANDLE th = CreateThread(nullptr, 0, [](void*) -> DWORD { return hook_audio_silence() ? 1 : 0; }, nullptr, 0, nullptr);
    const bool silent = th != nullptr;   // the thread logs the real result ("AUDIO game sound silenced" / "could NOT")
    if (th) CloseHandle(th);
    int n = 0;
    hook_api(L"user32.dll", "ClipCursor", reinterpret_cast<void*>(H_ClipCursor), &o_ClipCursor, n);
    hook_api(L"user32.dll", "SetCursorPos", reinterpret_cast<void*>(H_SetCursorPos), &o_SetCursorPos, n);
    hook_api(L"user32.dll", "GetCursorPos", reinterpret_cast<void*>(H_GetCursorPos), &o_GetCursorPos, n);
    hook_api(L"user32.dll", "GetPhysicalCursorPos", reinterpret_cast<void*>(H_GetPhys), &o_GetPhys, n);
    hook_api(L"user32.dll", "ShowCursor", reinterpret_cast<void*>(H_ShowCursor), &o_ShowCursor, n);
    hook_api(L"user32.dll", "SetCapture", reinterpret_cast<void*>(H_SetCapture), &o_SetCapture, n);
    hook_api(L"user32.dll", "RegisterRawInputDevices", reinterpret_cast<void*>(H_RegRaw), &o_RegRaw, n);
    hook_api(L"user32.dll", "GetRawInputData", reinterpret_cast<void*>(H_GetRawData), &o_GetRawData, n);
    hook_api(L"user32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(H_GetAsyncKeyState), &o_GetAsyncKeyState, n);
    hook_api(L"user32.dll", "GetKeyState", reinterpret_cast<void*>(H_GetKeyState), &o_GetKeyState, n);
    hook_api(L"user32.dll", "GetKeyboardState", reinterpret_cast<void*>(H_GetKeyboardState), &o_GetKeyboardState, n);
    hook_api(L"user32.dll", "GetForegroundWindow", reinterpret_cast<void*>(H_GetForegroundWindow), &o_GetForegroundWindow, n);
    hook_api(L"user32.dll", "GetActiveWindow", reinterpret_cast<void*>(H_GetActiveWindow), &o_GetActiveWindow, n);
    hook_api(L"user32.dll", "GetFocus", reinterpret_cast<void*>(H_GetFocus), &o_GetFocus, n);
    hook_api(L"user32.dll", "SetForegroundWindow", reinterpret_cast<void*>(H_SetForegroundWindow), &o_SetForegroundWindow, n);
    ClipCursor(nullptr);
    std::snprintf(g_status, sizeof g_status, "test run ON: %d/15 input hooks, sound %s, focus kept, keyboard/mouse/raw input hidden from the game", n,
                  silent ? "silenced in-process (see AUDIO line; nothing stored)" : "NOT silenced");
    rlog::Write("[testrun] NRTWVR_SIM=1 - %s", g_status);
}

bool on() { return g_on; }

void tick() {
    if (!g_on) return;
    if (!g_wnd) {
        HWND h = nullptr;
        EnumWindows(find_main, reinterpret_cast<LPARAM>(&h));
        if (!h) return;
        g_wnd = h;
        g_procUnicode = IsWindowUnicode(h) != FALSE;
        g_origProc = reinterpret_cast<WNDPROC>(g_procUnicode ? SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(focus_proc))
                                                             : SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(focus_proc)));
        // Raw input the game registered BEFORE our hook: register it again without capture / background flags.
        UINT n = 0;
        GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));
        RAWINPUTDEVICE d[16]{};
        if (n && n <= 16 && GetRegisteredRawInputDevices(d, &n, sizeof(RAWINPUTDEVICE)) != UINT(-1)) H_RegRaw(d, n, sizeof(RAWINPUTDEVICE));
        ClipCursor(nullptr);
        rlog::Write("[testrun] game window %p adopted: focus kept, %u raw-input registration(s) re-made without capture flags", h, n);
    }
}

void set_sound(bool on) { g_sound = on; rlog::Write("[testrun] sound %s", on ? "on" : "off"); }
void set_keys(bool on) {
    g_keys = on;
    rlog::Write("[testrun] keys %s - %s", on ? "ON" : "off", on ? "keyboard / mouse reach the game (window must be in front; JJ's input too!)"
                                                       : "the game sees no keyboard / mouse again");
}

SHORT real_key(int vk) { return o_GetAsyncKeyState ? o_GetAsyncKeyState(vk) : GetAsyncKeyState(vk); }

const char* status() {
    static char b[320];
    std::snprintf(b, sizeof b, "%s; keys %s; %u input reads/moves ignored so far; window %p; %llu sound buffers silenced", g_status,
                  g_keys.load() ? "PASS-THROUGH" : "hidden", g_notes.load(), g_wnd, static_cast<unsigned long long>(g_silenced.load()));
    return b;
}

}  // namespace nrtw::testrun
