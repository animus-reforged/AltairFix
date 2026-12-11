#include "Game/LeapWindow.h"

#include <algorithm>

namespace AltairFix::Game::PhysicsFix
{
    LeapTransition ClassifyLeapTransition(std::uint32_t eventId, std::uint32_t state, std::uint8_t acceptedBefore, std::uint8_t acceptedAfter)
    {
        constexpr std::uint32_t kLeapEventId = 0x29;
        if (eventId != kLeapEventId)
        {
            return LeapTransition::None;
        }
        if (state == 0 && acceptedBefore == 0 && acceptedAfter == 1)
        {
            return LeapTransition::Start;
        }
        if (state == 1 && acceptedBefore == 1 && acceptedAfter == 0)
        {
            return LeapTransition::End;
        }
        return LeapTransition::None;
    }

    void LeapWindow::Start(void* monitor, TimePoint now, Duration maxDuration)
    {
        const std::scoped_lock lock(mutex_);
        PruneExpiredLocked(now);
        const auto inserted = monitors_.insert(monitor).second;
        if (inserted)
        {
            const auto hardUntil = now + maxDuration;
            hardUntil_ = monitors_.size() == 1 ? hardUntil : std::max(hardUntil_, hardUntil);
        }
    }

    void LeapWindow::End(void* monitor, TimePoint now, Duration hold)
    {
        const std::scoped_lock lock(mutex_);
        PruneExpiredLocked(now);
        if (monitors_.erase(monitor) == 0)
        {
            return;
        }
        if (monitors_.empty())
        {
            holdUntil_ = now + hold;
        }
    }

    bool LeapWindow::IsActive(TimePoint now)
    {
        const std::scoped_lock lock(mutex_);
        PruneExpiredLocked(now);
        return !monitors_.empty() || now < holdUntil_;
    }

    std::size_t LeapWindow::ActiveCount() const
    {
        const std::scoped_lock lock(mutex_);
        return monitors_.size();
    }

    void LeapWindow::Reset()
    {
        const std::scoped_lock lock(mutex_);
        monitors_.clear();
        holdUntil_ = {};
        hardUntil_ = {};
    }

    void LeapWindow::PruneExpiredLocked(TimePoint now)
    {
        if (hardUntil_ != TimePoint{} && now >= hardUntil_)
        {
            monitors_.clear();
            holdUntil_ = {};
            hardUntil_ = {};
        }
    }
} // namespace AltairFix::Game::PhysicsFix
