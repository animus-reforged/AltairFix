cmake_minimum_required(VERSION 4.4)
project(AltairFix VERSION 1.0.0 LANGUAGES CXX)

# Snapshot the configured version for the configuration and logging modules.
set(ALTAIRFIX_VERSION "${PROJECT_VERSION}")

if(NOT MINGW)
    message(FATAL_ERROR
        "AltairFix targets 32-bit MinGW-w64. Configure with the 'mingw32' preset "
        "(cmake --preset mingw32). In CLion, enable the 'MinGW 32-bit Debug' CMake profile.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "AltairFix requires a 32-bit build, but the selected compiler produces "
        "${CMAKE_SIZEOF_VOID_P}-byte pointers.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/GameEnvironment.cmake)
include(cmake/Dependencies.cmake)

# The ASI entry point stays at the root of source/; feature code is grouped by
# responsibility in subdirectories such as source/Logging/.
add_library(AltairFix SHARED
    source/dllmain.cpp
    source/Config/Config.cpp
    source/Game/AchievementToasts.cpp
    source/Game/BackgroundAudio.cpp
    source/Game/ControllerFixes.cpp
    source/Game/BackgroundRender.cpp
    source/Game/CpuCoreLimit.cpp
    source/Mods/DdsTexture.cpp
    source/Mods/Deflate.cpp
    source/Mods/ForgeArchive.cpp
    source/Mods/ForgeDataFile.cpp
    source/Mods/ForgePacker.cpp
    source/Mods/Lzo.cpp
    source/Game/Executable.cpp
    source/Game/GraphicsTweaks.cpp
    source/Game/IntroSkip.cpp
    source/Game/LeapWindow.cpp
    source/Mods/ModArchive.cpp
    source/Mods/ModForgeHook.cpp
    source/Mods/ModLoader.cpp
    source/Mods/ModTextureHash.cpp
    source/Mods/ModTextureHook.cpp
    source/Game/PhysicsFix.cpp
    source/Game/RendererHook.cpp
    source/Game/TelemetryBlock.cpp
    source/Game/WindowedDevice.cpp
    source/Logging/Logging.cpp
    source/Paths/Paths.cpp
    source/UI/Direct3D9Overlay.cpp
    source/UI/DisplayMode.cpp
    source/UI/Input.cpp
    source/UI/Overlay.cpp
    source/UI/Ui.cpp)

# Tiny detection shim for the Ubisoft/Epic DX selector. It is built separately
# from the ASI and installed next to the game exe by tools/setup_dx9_shim.py.
add_library(AltairFixD3D10Shim SHARED
    source/Launcher/D3d10Shim.cpp)
set_target_properties(AltairFixD3D10Shim PROPERTIES
    PREFIX ""
    SUFFIX ".dll"
    OUTPUT_NAME "d3d10"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/shim"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/shim"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/shim")
target_include_directories(AltairFix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/source")
target_link_libraries(AltairFix PRIVATE
    imgui
    safetyhook::safetyhook
    spdlog::spdlog
    tomlplusplus::tomlplusplus
    user32
    ole32
    shell32
    uuid
    ws2_32
    winmm
    windowscodecs)

# The configuration module records this value in a freshly created
# AltairFix.toml and uses it in startup log records.
target_compile_definitions(AltairFix PRIVATE ALTAIRFIX_VERSION="${ALTAIRFIX_VERSION}")

# Keep the ASI a single-file drop-in. Without static runtime linking, llvm-mingw
# would make AltairFix.asi import libc++.dll and libunwind.dll, which the game
# does not ship.
target_link_options(AltairFix PRIVATE -static)

set_target_properties(AltairFix PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    RUNTIME_OUTPUT_DIRECTORY "${ALTAIRFIX_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${ALTAIRFIX_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${ALTAIRFIX_OUTPUT_DIR}"
)

include(cmake/DevTools.cmake)
