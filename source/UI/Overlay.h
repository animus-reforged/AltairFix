#ifndef ALTAIRFIX_UI_OVERLAY_H
#define ALTAIRFIX_UI_OVERLAY_H

#include "Game/Executable.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <d3d9.h>
#include <windows.h>

namespace AltairFix::UI::Overlay
{
    /// @brief Creates the ImGui context and initializes both backends.
    ///
    /// @param device Game's Direct3D 9 device.
    /// @param hwnd Game focus window.
    /// @param renderer Renderer detected from the executable.
    void Initialize(IDirect3DDevice9* device, HWND hwnd, Game::Renderer renderer);

    /// @brief Draws one overlay frame while the debug window or the welcome
    ///        notification is visible.
    void Render();

    /// @brief Records that the game has presented its first frame.
    /// @param source Present path that observed the frame ("device" or "swapchain").
    void NotifyGamePresented(const char* source);

    /// @brief Releases the ImGui DX9 objects before the game resets the device.
    void OnDeviceResetBegin();

    /// @brief Recreates the ImGui DX9 objects and, on success, reapplies the mode.
    /// @param device Game's Direct3D 9 device after the reset.
    /// @param succeeded Whether the device reset succeeded.
    void OnDeviceResetEnd(IDirect3DDevice9* device, bool succeeded);

    /// @brief Toggles the overlay window.
    void Toggle();

    /// @brief Returns true once initialization has been attempted.
    [[nodiscard]] bool IsInitialized();

    /// @brief Returns whether the overlay window is visible.
    [[nodiscard]] bool IsVisible();
} // namespace AltairFix::UI::Overlay

#endif // ALTAIRFIX_UI_OVERLAY_H
