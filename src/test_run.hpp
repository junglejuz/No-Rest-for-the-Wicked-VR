#pragma once
// ACVVR BUILD 4 - fake-headset test-run mode (launch.ini [ACVALHALLAVR] TestRun=1). Memory `sim-runs-keep-mouse-free`: an agent's
// sim run must leave JJ's PC usable - the game never grabs, moves, hides or clips his mouse, never reads his keyboard / mouse
// (GetAsyncKeyState / GetKeyState / GetKeyboardState / raw input / DirectInput keyboard+mouse report nothing), is muted, and keeps
// running when it loses focus (it always believes it is the active window). Ported from nioh3vr2/src/hooks.cpp (InstallEarlyHooks,
// FocusProc, pretend cursor), same rules. TestRun=0 (default) = nothing is hooked; a leftover session mute (RUN 2) is cleared.
// BUILD 5: sound is SILENCED in-process (IAudioRenderClient::ReleaseBuffer + AUDCLNT_BUFFERFLAGS_SILENT), never muted through the
// session (Windows stores a session mute per app: RUN 2's mute survived into plain launches, which never load this DLL).
// Our own F10 / panel key reads use real_key() (the original GetAsyncKeyState), so command.txt + F10 still work in a test run.
#include <windows.h>

namespace nrtw::testrun {
void init();                 // reads launch.ini TestRun; TestRun=0: clears a leftover session mute; hooks only when on
bool on();
void tick();                 // Present thread: adopt the game window (focus kept) once it exists; re-strip raw-input capture flags
void set_sound(bool on);     // `testrun sound on|off`
void set_keys(bool on);      // `testrun keys on|off`: fallback for a menu the pad cannot drive (mouse hover + click, Esc)
SHORT real_key(int vk);      // GetAsyncKeyState that the test-run hook never zeroes (the panel's F10)
const char* status();        // one line for `testrun status`
}  // namespace nrtw::testrun
