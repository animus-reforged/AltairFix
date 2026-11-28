/// @file PhysicsFix.h
/// @brief Runtime-selectable 60 FPS frame pacer for the high-FPS physics desync.

#ifndef ALTAIRFIX_GAME_PHYSICSFIX_H
#define ALTAIRFIX_GAME_PHYSICSFIX_H

#include <cstdint>
#include <string_view>

namespace AltairFix::Game::PhysicsFix
{
    /// Supported modes.
    enum class Mode : std::uint8_t
    {
        Off,   ///< No changes.
        Pacer, ///< Cap rendering at 60 FPS in the Present path.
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

    /// @brief Logs the applied mode once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::PhysicsFix

#endif // ALTAIRFIX_GAME_PHYSICSFIX_H
