#include "Game/BackgroundRender.h"

#include <spdlog/spdlog.h>

#include <atomic>

namespace
{
    /// Whether focus-loss messages are currently hidden from the game.
    std::atomic_bool g_renderUnfocused{false};
} // namespace

namespace AltairFix::Game
{
    void SetRenderUnfocused(bool enabled)
    {
        g_renderUnfocused.store(enabled, std::memory_order_relaxed);
        spdlog::info("[render] unfocused rendering toggled enabled={}", enabled);
    }

    bool IsRenderUnfocused()
    {
        return g_renderUnfocused.load(std::memory_order_relaxed);
    }
} // namespace AltairFix::Game
