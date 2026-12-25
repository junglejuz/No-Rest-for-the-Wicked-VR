<p align="center"><img src="https://cdn.cloudflare.steamstatic.com/steam/apps/1371980/capsule_616x353.jpg" alt="No Rest for the Wicked" width="616"></p>

# No Rest for the Wicked VR

A PC VR mod for **No Rest for the Wicked**. The game is shown in stereo 3D through a large window floating in front of you, like a diorama you can lean around. You play with a gamepad as usual. Free, not for sale.

![No Rest for the Wicked in VR](images/vr-gameplay.jpg)

## What it does

- **Stereo 3D.** Each eye gets its own view of the world, with real depth behind the window.
- **Head movement.** Lean left, right, up, down or closer and the view changes like a real diorama.
- **Two ways to make the 3D picture.** *Stereo Rebuild* (the default) draws one eye per picture and makes the other from it, which is faster. *Both eyes drawn* is the most exact and needs more from your graphics card.
- **HUD and menus.** The HUD floats at the window with its own size, distance and height, or can be hidden. Prompts, enemy health bars and the stamina wheel sit at the depth of the thing they belong to. The world stays in 3D behind menus.
- **Loading.** The loading screen stays up until the world is ready.
- **Settings panel in the headset.** Window size and distance, world scale, camera distance, resolution, sharpness, colour, game effects, and what surrounds the window (black, green for Virtual Desktop passthrough, or your room on headsets that support it).

![Left and right eye](images/stereo-pair.jpg)
*Left and right eye, from the game.*

![The settings panel](images/vr-panel.jpg)
*The settings panel.*

## What you need

- **No Rest for the Wicked** on PC.
- A PC VR headset and the software you use for PC VR games (for example Virtual Desktop, SteamVR or the Meta Quest Link app). Tested on a Quest 3 through Virtual Desktop with an RTX 4070 Ti.
- A gamepad. There are no motion controls.

This is an early version, and the game is in Early Access: a game update can break the mod until it is updated.

## Install

1. Download **NrtwVR-0.1.0.zip** from the [latest release](../../releases/latest) and unpack it.
2. Run **Install-NrtwVR.bat**. If Windows SmartScreen asks, choose *More info* > *Run anyway*. The installer finds the game, or asks you for its folder, and puts everything in place.
3. Make sure your headset software is the PC's active OpenXR runtime, and connect the headset.
4. Start the game with **Play No Rest for the Wicked VR** in the Start menu, or **NrtwVR-Launch-VR.bat** in the game folder.

Starting the game the normal way plays it flat, without VR.

## Controls

| Input | Action |
|---|---|
| Hold both thumbsticks for half a second, or **Insert** / **F10** | Open or close the settings panel (pauses the game) |
| **LB / RB** | Change section |
| **D-pad** or **left stick** | Move and adjust |
| **A** / **B** | Choose / close |

## If something is wrong

| Problem | What to do |
|---|---|
| The game starts flat | Start it with the VR launcher, not the normal way. If you did, add `-force-d3d11` to the game's launch options in Steam and start it from there. Check that your headset software is the active OpenXR runtime. |
| It runs too slowly | In the panel under **Picture**: set **Drawn size** to Quality or Balanced, or lower **Resolution**. |
| Edges of close things shimmer | **Picture** > **3D picture** > Both eyes drawn. |
| The window is off to one side | **Stage** > **Re-centre the stage**, or your headset's own recentre. |
| Anything else | Open an issue and attach `NrtwVR\NrtwVR.log` from the game folder. |

## Remove

Run **Uninstall-NrtwVR.bat** in the game folder, or *Uninstall No Rest for the Wicked VR* in the Start menu.

## Build from source

You need Visual Studio 2022 (C++), CMake, and the sources of [MinHook](https://github.com/TsudaKageyu/minhook), [Dear ImGui](https://github.com/ocornut/imgui) and the [OpenXR SDK](https://github.com/KhronosGroup/OpenXR-SDK).

```
cmake -S . -B build -A x64 -DMINHOOK_DIR=<minhook> -DIMGUI_DIR=<imgui> -DOPENXR_INC=<openxr-sdk>/include
cmake --build build --config Release
```

The mod is written to `build/out`. `tools/make_package.py` makes the zip; set `OPENXR_LOADER` to your `openxr_loader.dll` first.

## Credits and licence

GPL-3.0, see [LICENSE](LICENSE) and [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt). Stereo Rebuild is adapted from GOTGVR by BerZerker96. The way of giving each eye its own view was informed by scubasteve2365's OriWotWVR. Built with Dear ImGui, MinHook and the Khronos OpenXR loader.

No Rest for the Wicked and the image at the top belong to Moon Studios. This is an unofficial fan-made mod.
