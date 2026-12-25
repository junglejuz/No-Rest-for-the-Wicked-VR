cmake_minimum_required(VERSION 3.20)
project(NrtwVR LANGUAGES C CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Third-party sources (see README "Build from source"); override with -DMINHOOK_DIR=... and so on
set(MINHOOK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../references/minhook" CACHE PATH "MinHook source folder")
set(IMGUI_DIR   "${CMAKE_CURRENT_SOURCE_DIR}/../references/imgui" CACHE PATH "Dear ImGui source folder")
set(OPENXR_INC  "${CMAKE_CURRENT_SOURCE_DIR}/../build_openxr/include" CACHE PATH "OpenXR headers folder (contains openxr/openxr.h)")

# MinHook static library
add_library(minhook STATIC
    "${MINHOOK_DIR}/src/buffer.c"
    "${MINHOOK_DIR}/src/hook.c"
    "${MINHOOK_DIR}/src/trampoline.c"
    "${MINHOOK_DIR}/src/hde/hde64.c"
)
target_include_directories(minhook PUBLIC "${MINHOOK_DIR}/include")

# Dear ImGui static library (DX11 backend only — driven by XInput/keyboard)
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)
target_include_directories(imgui PUBLIC "${IMGUI_DIR}")

# 1. winhttp.dll proxy (x64)
set(WINHTTP_ASM_OBJ "${CMAKE_CURRENT_BINARY_DIR}/winhttp_proxy.obj")
add_custom_command(
    OUTPUT "${WINHTTP_ASM_OBJ}"
    COMMAND "${CMAKE_ASM_MASM_COMPILER}" /c /nologo "/Fo${WINHTTP_ASM_OBJ}" "${CMAKE_CURRENT_SOURCE_DIR}/src/winhttp_proxy.asm"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/winhttp_proxy.asm"
    COMMENT "Assembling winhttp_proxy.asm"
)
add_library(winhttp SHARED
    src/winhttp_proxy.cpp
    "${WINHTTP_ASM_OBJ}"
    src/winhttp_proxy.def
)
set_target_properties(winhttp PROPERTIES
    OUTPUT_NAME "winhttp"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out"
)

# 2. NrtwVRNative.dll (OpenXR native stereo diorama + ImGui VR menu)
add_library(NrtwVRNative SHARED
    src/main.cpp
    src/test_run.cpp
    src/xr_host.cpp
    src/vr_menu.cpp
    src/recon/recon.cpp
)
target_include_directories(NrtwVRNative PRIVATE "${OPENXR_INC}")
target_link_libraries(NrtwVRNative PRIVATE
    minhook
    imgui
    d3d11
    d3dcompiler
    dxgi
    ole32
    user32
)
# Offline panel preview (tools/panel_preview.cpp): renders each panel tab to a BMP without the game
add_executable(panel_preview tools/panel_preview.cpp src/vr_menu.cpp)
target_include_directories(panel_preview PRIVATE "${OPENXR_INC}")
target_link_libraries(panel_preview PRIVATE imgui d3d11 dxgi)

set_target_properties(NrtwVRNative PROPERTIES
    OUTPUT_NAME "NrtwVRNative"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out/NrtwVR"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out/NrtwVR"
)

# Offline check of the world-attached HUD (no game needed): run from the project folder
add_executable(test_worldhud tools/test_worldhud.cpp)
target_link_libraries(test_worldhud PRIVATE minhook d3d11 d3dcompiler)

add_executable(test_loadhold tools/test_loadhold.cpp)
add_executable(test_menupage tools/test_menupage.cpp)
target_link_libraries(test_menupage PRIVATE minhook d3d11 d3dcompiler)

add_executable(test_hold tools/test_hold.cpp)

add_executable(test_handover tools/test_handover.cpp)

# Offline check of motion at any frame rate below the headset's
add_executable(test_flow tools/test_flow.cpp)

# Offline check of the panel switches: game values handed back, settings file, picture shader (run from the project folder)
add_executable(test_gamefx tools/test_gamefx.cpp)
target_link_libraries(test_gamefx PRIVATE d3d11 d3dcompiler)

# Offline check of Stereo Rebuild on a scene with a known answer
add_executable(test_rebuild tools/test_rebuild.cpp src/recon/recon.cpp)
target_link_libraries(test_rebuild PRIVATE d3d11 d3dcompiler)
