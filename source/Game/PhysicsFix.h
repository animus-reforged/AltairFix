/// @file PhysicsFix.h
/// @brief Runtime-selectable fixes for the high-FPS physics desync.

#ifndef ALTAIRFIX_GAME_PHYSICSFIX_H
#define ALTAIRFIX_GAME_PHYSICSFIX_H

#include "Game/Executable.h"

#include <cstdint>
#include <string_view>

namespace AltairFix::Game::PhysicsFix
{
    /// Supported physics/high-FPS modes.
    enum class Mode : std::uint8_t
    {
        Off,      ///< No changes.
        Pacer,    ///< Cap rendering at 60 FPS in the Present path.
        Leap,     ///< Real-time Havok timestep during an accepted Leap of Faith.
        Variable, ///< Real-time Havok timestep for all gameplay.
    };

    /// @brief Parses a config value; unknown values map to Off.
    [[nodiscard]] Mode FromString(std::string_view value);

    /// @brief Returns the config spelling of a mode.
    [[nodiscard]] std::string_view ToString(Mode mode);

    /// @brief Sets the active mode at runtime.
    void SetMode(Mode mode);

    /// @brief Returns the active mode.
    [[nodiscard]] Mode Current();

    /// @brief Paces one presented frame when Pacer mode is active.
    void OnPresent();

    /// @brief Installs the Leap monitor and Havok timestep hooks once.
    ///
    /// Runs from the hook worker thread, never under the loader lock. The
    /// hooks are installed regardless of the current mode so the overlay can
    /// switch modes at runtime.
    ///
    /// @param renderer Detected renderer.
    void InstallLeapHooks(Renderer renderer);

    /// @brief Logs the applied mode once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::PhysicsFix

#endif // ALTAIRFIX_GAME_PHYSICSFIX_H
