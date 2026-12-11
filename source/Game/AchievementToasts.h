/// @file AchievementToasts.h
/// @brief Achievement harvest and in-game toast text queue.
///
/// The PC executable still tracks the 44 console achievements in-engine
/// (scimitar::Accomplishment), but the platform output
/// (XenonAccomplishmentOutput slot 9) is an empty stub. This module hooks
/// that stub, copies the accomplishment's in-game name string, and queues it
/// for the ImGui overlay. It also applies the Defender of the People event
/// fix.

#ifndef ALTAIRFIX_GAME_ACHIEVEMENTTOASTS_H
#define ALTAIRFIX_GAME_ACHIEVEMENTTOASTS_H

#include "Game/Executable.h"

#include <cstdint>
#include <string>
#include <vector>

namespace AltairFix::Game::AchievementToasts
{
    /// @brief Enables or disables harvesting completions into toasts.
    void SetEnabled(bool enabled);

    /// @brief Returns whether toast harvesting is enabled.
    [[nodiscard]] bool IsEnabled();

    /// @brief Enables or disables the Defender of the People fix.
    ///
    /// The byte patch itself is applied at install time; toggling at runtime
    /// only gates the retroactive pass (restart required for the patch).
    void SetDefenderEnabled(bool enabled);

    /// @brief Returns whether the Defender fix is enabled.
    [[nodiscard]] bool IsDefenderEnabled();

    /// @brief Installs the unlock hook and Defender patch.
    ///
    /// @param renderer Detected renderer; other builds are skipped.
    void Install(Renderer renderer);

    /// @brief Drains queued toast texts. Called from the overlay thread.
    ///
    /// @param[out] out Receives the pending texts in completion order.
    void TakePendingToasts(std::vector<std::string>& out);

    /// @brief Whether toasts are pending or recently shown.
    ///
    /// The overlay uses this to keep rendering frames while a toast is on
    /// screen even when the settings window is hidden.
    [[nodiscard]] bool HasActiveToasts();

    /// @brief One row of the achievement tracker.
    struct TrackerRow
    {
        int slot = -1;

        /// In-game accomplishment text (forge payload string). Empty until a
        /// save with the manager loaded is present.
        std::string text;

        /// 0 = inactive, 1 = active, 2 = completed.
        int state = 0;

        /// Whether numeric progress is available for this monitor type.
        bool hasProgress = false;

        /// Milliseconds instead of a plain count (BracketTimeLapse).
        bool isTime = false;

        std::uint32_t current = 0;
        std::uint32_t target = 0;
    };

    /// @brief Reads all 44 achievement rows from the running game.
    ///
    /// @param[out] out Receives rows in slot order; empty when no save with
    ///             the accomplishment manager is loaded yet.
    void GetTrackerRows(std::vector<TrackerRow>& out);

    /// @brief Throttled retroactive Defender correction. Called per frame.
    void DefenderPassTick();

    /// @brief Logs the applied settings once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::AchievementToasts

#endif // ALTAIRFIX_GAME_ACHIEVEMENTTOASTS_H
