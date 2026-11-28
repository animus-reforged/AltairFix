/// @file TelemetryBlock.h
/// @brief Optional blocking of the game's telemetry / Game Connect requests.

#ifndef ALTAIRFIX_GAME_TELEMETRYBLOCK_H
#define ALTAIRFIX_GAME_TELEMETRYBLOCK_H

#include <cstdint>
#include <string_view>

namespace AltairFix::Game
{
    /// Supported telemetry modes.
    enum class Mode : std::uint8_t
    {
        Off,  ///< No blocking.
        Dns,  ///< Fail gconnect.ubi.com DNS lookups.
        Flag, ///< Set the game's /notracking flag (also disables analytics).
    };

    /// @brief Parses a config value; unknown values map to Off.
    [[nodiscard]] Mode FromString(std::string_view value);

    /// @brief Returns the config spelling of a mode.
    [[nodiscard]] std::string_view ToString(Mode mode);

    /// @brief Sets the active mode and applies its side effects immediately.
    void SetMode(Mode mode);

    /// @brief Returns the active mode.
    [[nodiscard]] Mode Current();

    /// @brief Installs the Winsock hook once, from a worker thread.
    void InstallTelemetryBlock();
} // namespace AltairFix::Game

#endif // ALTAIRFIX_GAME_TELEMETRYBLOCK_H
