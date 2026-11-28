/// @file DisplayMode.h
/// @brief Win32 window modes for the game, switchable from the overlay.
///
/// These modes change only the game window's style, z-order, position and size.
/// The DX9 device is never reset, so its backbuffer and ImGui device objects
/// stay valid and switching is instant. The windowed modes use the device's
/// backbuffer size, so the image is shown 1:1 instead of being stretched.

#ifndef ALTAIRFIX_UI_DISPLAYMODE_H
#define ALTAIRFIX_UI_DISPLAYMODE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <d3d9.h>
#include <windows.h>

#include <cstdint>
#include <string_view>

namespace AltairFix::UI::DisplayMode
{
    /// Supported window modes, in the order shown by the overlay.
    enum class Mode : std::uint8_t
    {
        Fullscreen,
        BorderlessFullscreen,
        BorderlessWindowed,
        Windowed,
    };

    /// @brief Parses a @c [display].mode value; unknown values map to Fullscreen.
    [[nodiscard]] Mode FromString(std::string_view value);

    /// @brief Returns the config spelling of a mode.
    [[nodiscard]] std::string_view ToString(Mode mode);

    /// @brief Captures the game window, its backbuffer size and the configured mode.
    ///
    /// Called once when the overlay initializes. The configured mode is applied
    /// immediately. If the device does not report a backbuffer size, the current
    /// client area is used instead.
    ///
    /// @param device Game's Direct3D 9 device, used to read the render size.
    /// @param hwnd Game window to restyle.
    /// @param configuredMode Value of @c [display].mode from AltairFix.toml.
    void Initialize(IDirect3DDevice9* device, HWND hwnd, std::string_view configuredMode);

    /// @brief Applies a mode immediately and records it as the current mode.
    void Apply(Mode mode);

    /// @brief Selects a mode from the overlay. A required backbuffer reset is
    ///        deferred until @c ApplyPendingBackbufferSync so it never runs in
    ///        the middle of an ImGui frame.
    void Select(Mode mode);

    /// @brief Performs a deferred backbuffer reset, if one was requested.
    void ApplyPendingBackbufferSync();

    /// @brief Returns whether Borderless Fullscreen is the active mode.
    [[nodiscard]] bool IsBorderlessFullscreen();

    /// @brief Returns the current monitor's native resolution.
    [[nodiscard]] bool MonitorResolution(std::uint32_t& width, std::uint32_t& height);

    /// @brief Reapplies the current mode, for example after a display change.
    void Refresh();

    /// @brief Confines the cursor to the game window after it gains focus.
    void OnFocusGained();

    /// @brief Releases the cursor when the game window loses focus.
    void OnFocusLost();

    /// @brief Updates the render size and reapplies the mode after a device Reset.
    /// @param device Game's Direct3D 9 device after the reset.
    void OnDeviceReset(IDirect3DDevice9* device);

    /// @brief Returns the last applied mode.
    [[nodiscard]] Mode Current();

    /// @brief Returns whether display control has been initialized.
    [[nodiscard]] bool IsInitialized();

    /// @brief Returns the captured backbuffer width, or 0 before initialization.
    [[nodiscard]] int RenderWidth();

    /// @brief Returns the captured backbuffer height, or 0 before initialization.
    [[nodiscard]] int RenderHeight();
} // namespace AltairFix::UI::DisplayMode

#endif // ALTAIRFIX_UI_DISPLAYMODE_H
