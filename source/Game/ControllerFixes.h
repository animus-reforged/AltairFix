/// @file ControllerFixes.h
/// @brief Runtime XInput, hotplug and PS3-style controller fixes.

#ifndef ALTAIRFIX_GAME_CONTROLLERFIXES_H
#define ALTAIRFIX_GAME_CONTROLLERFIXES_H

namespace AltairFix::Game::ControllerFixes
{
    void SetXInputEnabled(bool enabled);
    [[nodiscard]] bool IsXInputEnabled();

    void SetHotplugEnabled(bool enabled);
    [[nodiscard]] bool IsHotplugEnabled();

    void SetPs3Controls(bool enabled);
    [[nodiscard]] bool IsPs3Controls();

    /// @brief Installs the per-frame pad-proxy hooks once, from a worker thread.
    ///
    /// Covers the PadProxyPC::Update entry hook (hotplug scanning) and its
    /// tail hook, which clears pad state while the overlay owns input.
    void Install();

    /// @brief Logs the applied settings once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::ControllerFixes

#endif // ALTAIRFIX_GAME_CONTROLLERFIXES_H
