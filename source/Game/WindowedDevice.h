/// @file WindowedDevice.h
/// @brief Forces the game to create a windowed Direct3D device.
///
/// Both retail builds hard-code their fullscreen query to `return 1`. That
/// value selects the window style, the D3D9/DXGI `Windowed` flag and the
/// swap-chain fullscreen state before AltairFix can change the window. Hooking
/// that query to return 0 makes the game start in a resizable window, so the
/// Display tab can switch between all four modes without resetting the device.

#ifndef ALTAIRFIX_GAME_WINDOWEDDEVICE_H
#define ALTAIRFIX_GAME_WINDOWEDDEVICE_H

#include "Game/Executable.h"

namespace AltairFix::Game
{
    /// @brief Installs a signature-gated hook on the game's fullscreen getter.
    ///
    /// @param renderer Renderer detected from the executable import table.
    ///
    /// @note Call after @c DLL_PROCESS_ATTACH has returned so safetyhook does
    ///       not suspend threads under the loader lock. The hook must be in
    ///       place before the game creates its window and device.
    void InstallWindowedDeviceHook(Renderer renderer);

    /// @brief Returns whether the fullscreen getter hook is active.
    [[nodiscard]] bool IsWindowedDeviceHookInstalled();
} // namespace AltairFix::Game

#endif // ALTAIRFIX_GAME_WINDOWEDDEVICE_H
