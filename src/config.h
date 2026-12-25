#pragma once
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// NrtwVR settings (NrtwVR\NrtwVR.ini). Defaults = the setup settled in the headset (Quest 3 + Virtual Desktop).
struct VrConfig {
    // Stage
    float stageWidth    = 3.50f;   // metres (16:9 window into the island)
    float stageDistance = 3.00f;   // metres
    float stageHeight   = 0.00f;   // metres up/down from eye height
    float worldScale    = 1.00f;   // one number for size + depth: higher = bigger world, further behind the glass; lower = miniature near the glass
    float focusDist     = 0.00f;   // test only: >0 = glass depth in game metres, replaces World scale
    float cameraShake   = 0.00f;   // the game's camera shake: 0 = none, 1 = the game's own
    float cameraDist    = 1.00f;   // how far the game's camera stays from the hero, x the game's own

    // HUD (game UI as its own panel, VR_HUD_GUIDE)
    int   hudMode       = 1;       // 1 = own layer at the glass, 2 = hidden (0 = always inside the picture, tests only: in stereo it lands at infinity)
    float hudScale      = 1.00f;   // the game's own HUD canvas scale: every element shrinks in its own corner
    float hudForward    = 0.10f;   // metres in front of the stage glass
    float hudHeight     = 0.00f;   // metres up/down from the stage centre
    int   hudWorld      = 1;       // prompts, health bars, markers: 1 = at the depth of the thing they belong to, 0 = on the glass
    bool  menuWorld3D   = true;    // a menu page is open: true = the world behind it stays in 3D, false = flat, the page inside the picture
    float hudPull       = 0.00f;   // test only: 0..0.5 = bring those pieces this part of the way towards you

    // Picture
    float resScale      = 1.00f;   // eye image width = headset pixel density across the stage x this
    float sharpen       = 0.35f;   // CAS sharpening strength (0..1)
    int   pictureMode   = 0;       // 0 = Auto (Steady on VD, Floating Panel on SteamVR), 1 = Steady, 2 = Floating Panel
    int   upscale       = 1;       // size the game draws at before DLSS/FSR enlarges it: 0 = as set in the game, 1 = full, 2 = quality, 3 = balanced, 4 = performance
    int   stereoWay     = 1;       // 0 = the game draws both eyes, 1 = Stereo Rebuild: it draws one, the other is made from it
    float brightness    = 1.00f, contrast = 1.00f, colour = 1.00f;   // our own, on the finished picture (HUD panel untouched)
    bool  motionBlur    = false;   // true = as set in the game; false = off (VR_ESSENTIALS 7)
    bool  depthBlur     = true, reflections = true, fogLight = true, bounceLight = true;   // true = as set in the game
    bool  halfRate      = false;   // one new picture every second headset frame
    bool  repeatPictures = false;  // true = a refresh without a new game picture shows the last one again (Virtual Desktop then counts ~90)
    int   surround      = 0;       // 0 = Black, 1 = Chroma-key green (VD passthrough), 2 = Transparent
    int   mirror        = 1;       // desktop window: 0 = leave it, 1 = copy of the left eye (cheap), 2 = extra flat render (costly)

    // VR / runtime
    bool  autoStart     = true;
    bool  tests         = false;   // ini only ([VR] Tests=1): the panel's TESTS tab and the automatic self-check pictures
    std::string runtimeJson;       // optional per-process XR_RUNTIME_JSON (fake headset)

    // Menu
    float menuSize      = 1.00f;
    float menuDistance  = 1.55f;
    float menuHeight    = 0.00f;

    // Not shown in the panel (live switches / tests, PLAN.md TEST PLAN P1)
    int   captureMode   = 0;       // 0 = camera renders into our eye image, 1 = copy the view's own output afterwards
    bool  camPosShift   = true;    // move the camera transform per eye (true) or only its view matrix (false)
    bool  eyeViews      = true;
    int   flipPicture   = 1;       // +1 = turn the eye picture right way up (Unity draws render textures upside down on D3D11), +2 = mirror left-right    // one MoonRenderPipelineView per eye (own TAA / DLSS history); false = both eyes share the game's view

    // Panel compat (old name, unused)
    bool  desktopMirror = true;

    void ResetDefaults() {
        std::string keepRt = runtimeJson; const bool keepTests = tests;
        *this = VrConfig{};
        runtimeJson = keepRt; tests = keepTests;
    }

    static float ReadFloat(const char* sec, const char* key, float def, const char* path) {
        char buf[64] = {};
        GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), path);
        return buf[0] ? (float)atof(buf) : def;
    }
    static int ReadInt(const char* sec, const char* key, int def, const char* path) {
        return (int)GetPrivateProfileIntA(sec, key, def, path);
    }

    void Load(const std::string& path) {
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) { Save(path); return; }
        const char* p = path.c_str();
        stageWidth    = ReadFloat("Stage", "Width", stageWidth, p);
        stageDistance = ReadFloat("Stage", "Distance", stageDistance, p);
        worldScale    = ReadFloat("Stage", "WorldScale", worldScale, p);
        focusDist     = ReadFloat("Stage", "FocusDistance", focusDist, p);
        stageHeight   = ReadFloat("Stage", "Height", stageHeight, p);
        cameraShake   = ReadFloat("Camera", "Shake", cameraShake, p);
        cameraDist    = ReadFloat("Camera", "Distance", cameraDist, p);
        hudMode       = ReadInt("HUD", "Mode", hudMode, p);
        if (hudMode == 0) hudMode = 1;
        hudScale      = ReadFloat("HUD", "Size", hudScale, p);
        hudForward    = ReadFloat("HUD", "Forward", hudForward, p);
        hudHeight     = ReadFloat("HUD", "Height", hudHeight, p);
        hudWorld      = ReadInt("HUD", "OnObjects", hudWorld, p);
        menuWorld3D   = ReadInt("HUD", "MenusIn3D", menuWorld3D ? 1 : 0, p) != 0;

        resScale      = ReadFloat("Picture", "ResolutionScale", resScale, p);
        sharpen       = ReadFloat("Picture", "Sharpen", sharpen, p);
        pictureMode   = ReadInt("Picture", "PictureMode", pictureMode, p);
        surround      = ReadInt("Picture", "Surround", surround, p);
        upscale       = ReadInt("Picture", "DrawSize", upscale, p);
        stereoWay     = ReadInt("Picture", "StereoRebuild", stereoWay, p);
        brightness    = ReadFloat("Picture", "Brightness", brightness, p);
        contrast      = ReadFloat("Picture", "Contrast", contrast, p);
        colour        = ReadFloat("Picture", "Colour", colour, p);
        repeatPictures = ReadInt("Picture", "RepeatPictures", repeatPictures ? 1 : 0, p) != 0;
        halfRate      = ReadInt("Picture", "HalfRate", halfRate ? 1 : 0, p) != 0;
        motionBlur    = ReadInt("Effects", "MotionBlur", motionBlur ? 1 : 0, p) != 0;
        depthBlur     = ReadInt("Effects", "DepthBlur", depthBlur ? 1 : 0, p) != 0;
        reflections   = ReadInt("Effects", "Reflections", reflections ? 1 : 0, p) != 0;
        fogLight      = ReadInt("Effects", "FogLight", fogLight ? 1 : 0, p) != 0;
        bounceLight   = ReadInt("Effects", "BounceLight", bounceLight ? 1 : 0, p) != 0;
        mirror        = ReadInt("Picture", "DesktopMirror", mirror, p);

        autoStart     = ReadInt("VR", "AutoStart", autoStart ? 1 : 0, p) != 0;
        tests         = ReadInt("VR", "Tests", tests ? 1 : 0, p) != 0;
        char rtBuf[512] = {};
        GetPrivateProfileStringA("VR", "RuntimeJson", "", rtBuf, sizeof(rtBuf), p);
        runtimeJson = rtBuf;
        captureMode   = ReadInt("VR", "CaptureMode", captureMode, p);
        camPosShift   = ReadInt("VR", "CameraPositionShift", camPosShift ? 1 : 0, p) != 0;
        eyeViews      = ReadInt("VR", "EyeViews", eyeViews ? 1 : 0, p) != 0;
        flipPicture   = ReadInt("VR", "FlipPicture", flipPicture, p);

        menuSize      = ReadFloat("Menu", "Size", menuSize, p);
        menuDistance  = ReadFloat("Menu", "Distance", menuDistance, p);
        menuHeight    = ReadFloat("Menu", "Height", menuHeight, p);
        desktopMirror = mirror != 0;
    }

    void Save(const std::string& path) const {
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return;
        fprintf(f, "[Stage]\r\n");
        fprintf(f, "Width=%.2f\r\nDistance=%.2f\r\nWorldScale=%.2f\r\nFocusDistance=%.2f\r\nHeight=%.2f\r\n",
                stageWidth, stageDistance, worldScale, focusDist, stageHeight);
        fprintf(f, "\r\n[Camera]\r\nShake=%.2f\r\nDistance=%.2f\r\n", cameraShake, cameraDist);
        fprintf(f, "\r\n[HUD]\r\nMode=%d\r\nSize=%.2f\r\nForward=%.2f\r\nHeight=%.2f\r\nOnObjects=%d\r\nMenusIn3D=%d\r\n", hudMode, hudScale, hudForward, hudHeight, hudWorld, menuWorld3D ? 1 : 0);
        fprintf(f, "\r\n[Picture]\r\n");
        fprintf(f, "ResolutionScale=%.2f\r\nSharpen=%.2f\r\nPictureMode=%d\r\nSurround=%d\r\nDesktopMirror=%d\r\nDrawSize=%d\r\nBrightness=%.2f\r\nContrast=%.2f\r\nColour=%.2f\r\nHalfRate=%d\r\nStereoRebuild=%d\r\nRepeatPictures=%d\r\n",
                resScale, sharpen, pictureMode, surround, mirror, upscale, brightness, contrast, colour, halfRate ? 1 : 0, stereoWay, repeatPictures ? 1 : 0);
        fprintf(f, "\r\n[Effects]\r\nMotionBlur=%d\r\nDepthBlur=%d\r\nReflections=%d\r\nFogLight=%d\r\nBounceLight=%d\r\n",
                motionBlur ? 1 : 0, depthBlur ? 1 : 0, reflections ? 1 : 0, fogLight ? 1 : 0, bounceLight ? 1 : 0);
        fprintf(f, "\r\n[VR]\r\n");
        fprintf(f, "AutoStart=%d\r\nRuntimeJson=%s\r\nCaptureMode=%d\r\nCameraPositionShift=%d\r\nEyeViews=%d\r\nFlipPicture=%d\r\n",
                autoStart ? 1 : 0, runtimeJson.c_str(), captureMode, camPosShift ? 1 : 0, eyeViews ? 1 : 0, flipPicture);
        if (tests) fprintf(f, "Tests=1\r\n");
        fprintf(f, "\r\n[Menu]\r\n");
        fprintf(f, "Size=%.2f\r\nDistance=%.2f\r\nHeight=%.2f\r\n", menuSize, menuDistance, menuHeight);
        fclose(f);
    }
};
