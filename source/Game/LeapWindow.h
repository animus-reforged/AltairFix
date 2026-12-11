/// @file LeapWindow.h
/// @brief Tracks accepted Leap-of-Faith windows for the physics fix.
///
/// The game advances Havok with a timestep floored at 1/60 s
/// (FUN_004269B0) while animation and clip code advance with the real frame
/// delta. Above 60 FPS the falling body therefore outruns the leap clip and
/// reaches the haystack before the clip reaches its catch phase. While a
/// tracked Leap window is active, the physics hook steps Havok with the
/// real frame delta instead, putting both clocks on the same timeline.

#ifndef ALTAIRFIX_GAME_LEAPWINDOW_H
#define ALTAIRFIX_GAME_LEAPWINDOW_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace AltairFix::Game::PhysicsFix
{
    /// @brief Confirmed transitions observed after the original Leap handler runs.
    enum class LeapTransition : std::uint8_t
    {
        None,
        Start,
        End,
    };

    /// @brief Classifies only transitions accepted by the original Leap handler.
    ///
    /// @param eventId Event id from the monitor event (0x29 is LeapOfFaithEvent).
    /// @param state Event state (0 = leap start, 1 = leap end).
    /// @param acceptedBefore Monitor accepted flag before the original handler.
    /// @param acceptedAfter Monitor accepted flag after the original handler.
    [[nodiscard]] LeapTransition ClassifyLeapTransition(std::uint32_t eventId, std::uint32_t state, std::uint8_t acceptedBefore, std::uint8_t acceptedAfter);

    /// @brief Tracks accepted Leap monitors, a post-end hold, and a hard bound.
    class LeapWindow
    {
    public:
        LeapWindow() noexcept = default;

        using Clock = std::chrono::steady_clock;
        using TimePoint = Clock::time_point;
        using Duration = Clock::duration;

        /// @brief Records an accepted Leap start for one monitor instance.
        void Start(void* monitor, TimePoint now, Duration maxDuration);

        /// @brief Records a Leap end and holds the window after the final monitor.
        void End(void* monitor, TimePoint now, Duration hold);

        /// @brief Returns whether the window is active, clearing expired state.
        [[nodiscard]] bool IsActive(TimePoint now);

        /// @brief Returns the number of currently tracked monitors.
        [[nodiscard]] std::size_t ActiveCount() const;

        /// @brief Clears all active monitors and timing state.
        void Reset();

    private:
        void PruneExpiredLocked(TimePoint now);

        mutable std::mutex mutex_;
        std::unordered_set<void*> monitors_;
        TimePoint holdUntil_;
        TimePoint hardUntil_;
    };
} // namespace AltairFix::Game::PhysicsFix

#endif // ALTAIRFIX_GAME_LEAPWINDOW_H
