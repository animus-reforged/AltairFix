#include "Game/PhysicsFix.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>

// timeBeginPeriod/timeEndPeriod live in winmm.
#include <mmsystem.h>

namespace
{
    using AltairFix::Game::PhysicsFix::Mode;

    /// Active mode, shared with the Present hook.
    std::atomic<Mode> g_mode{Mode::Off};

    /// Pacer state.
    LARGE_INTEGER g_frequency{};
    LARGE_INTEGER g_nextFrame{};
    long long g_frameTicks = 0;
    bool g_pacerReady = false;

    /// @brief Initializes the 60 Hz deadline clock on first use.
    void EnsurePacer()
    {
        if (g_pacerReady)
        {
            return;
        }

        if (QueryPerformanceFrequency(&g_frequency) == FALSE || g_frequency.QuadPart <= 0)
        {
            g_frameTicks = 0;
        }
        else
        {
            g_frameTicks = std::max<long long>(g_frequency.QuadPart / 60, 1);
        }

        g_nextFrame.QuadPart = 0;
        g_pacerReady = true;
        timeBeginPeriod(1);
    }
} // namespace

namespace AltairFix::Game::PhysicsFix
{
    Mode FromString(std::string_view value)
    {
        if (value == "pacer")
        {
            return Mode::Pacer;
        }
        return Mode::Off;
    }

    std::string_view ToString(Mode mode)
    {
        switch (mode)
        {
        case Mode::Off:
            return "off";
        case Mode::Pacer:
            return "pacer";
        }
        return "off";
    }

    void SetMode(Mode mode)
    {
        const Mode previous = g_mode.exchange(mode, std::memory_order_acq_rel);
        if (previous == mode)
        {
            return;
        }

        g_nextFrame.QuadPart = 0;
        spdlog::info("[physics] mode changed from={} to={}", ToString(previous), ToString(mode));
    }

    Mode Current()
    {
        return g_mode.load(std::memory_order_relaxed);
    }

    void OnPresent()
    {
        if (g_mode.load(std::memory_order_relaxed) != Mode::Pacer)
        {
            return;
        }

        EnsurePacer();
        if (g_frameTicks <= 0)
        {
            return;
        }

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (g_nextFrame.QuadPart == 0)
        {
            g_nextFrame = now;
        }

        // Never build up a backlog after a stall or a vsync-blocked frame.
        if (now.QuadPart > g_nextFrame.QuadPart + g_frameTicks)
        {
            g_nextFrame = now;
        }

        const double remainingMs = static_cast<double>(g_nextFrame.QuadPart - now.QuadPart) * 1000.0 / static_cast<double>(g_frequency.QuadPart);
        if (remainingMs > 2.0)
        {
            Sleep(static_cast<DWORD>(remainingMs - 1.0));
            QueryPerformanceCounter(&now);
        }

        while (now.QuadPart < g_nextFrame.QuadPart)
        {
            QueryPerformanceCounter(&now);
            YieldProcessor();
        }

        g_nextFrame.QuadPart += g_frameTicks;
        g_nextFrame.QuadPart = std::max(g_nextFrame.QuadPart, now.QuadPart);
    }

    void LogStatus()
    {
        spdlog::info("[physics] mode={}", ToString(Current()));
    }
} // namespace AltairFix::Game::PhysicsFix
