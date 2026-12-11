#include "Game/PhysicsFix.h"

#include "Game/LeapWindow.h"
#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <utility>

// timeBeginPeriod/timeEndPeriod live in winmm.
#include <mmsystem.h>

namespace
{
    using AltairFix::Game::PhysicsFix::ClassifyLeapTransition;
    using AltairFix::Game::PhysicsFix::LeapTransition;
    using AltairFix::Game::PhysicsFix::LeapWindow;
    using AltairFix::Game::PhysicsFix::Mode;

    /// Preferred image base of the executable (fixed; no ASLR flag set).
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// FUN_004269B0 stores the physics timestep to [PhysicWorld+0x808]
    /// and then passes the same value to the Havok step. Hooking the store
    /// replaces both the stored value and the step argument consistently.
    constexpr std::uintptr_t kHavokDtStoreAddress = 0x00426BDF;
    constexpr std::array<std::uint8_t, 8> kHavokDtStoreSignature = {0xF3, 0x0F, 0x11, 0x86, 0x08, 0x08, 0x00, 0x00};

    /// The engine's real frame delta in seconds, set once per frame by
    /// FUN_0093e0f0 from the QPC-based frame timer. Animation/clip code
    /// advances with this delta; stock Havok does not.
    constexpr std::uintptr_t kRawDeltaAddress = 0x0192DDA8;

    /// LeapOfFaithEventMonitor::HandleEvent (FUN_00C6C940).
    constexpr std::uintptr_t kLeapMonitorAddress = 0x00C6C940;
    constexpr std::array<std::uint8_t, 15> kLeapMonitorSignature = {
        0x55,
        0x8B,
        0xEC,
        0x83,
        0xE4,
        0xF0,
        0x83,
        0xEC,
        0x24,
        0x53,
        0x56,
        0x8B,
        0x75,
        0x08,
        0x83,
    };
    constexpr std::size_t kLeapEventIdOffset = 0x08;
    constexpr std::size_t kLeapEventStateOffset = 0x10;
    constexpr std::size_t kLeapAcceptedFlagOffset = 0x360;

    /// Post-end hold covering the haystack catch transition, and the hard
    /// bound after which a leaked window is dropped.
    constexpr auto kLeapCatchHold = std::chrono::seconds(1);
    constexpr auto kLeapSafetyBound = std::chrono::seconds(10);

    /// The ceiling used by FUN_004269B0 for the physics timestep.
    constexpr float kMaxPhysicsDelta = 0.05F;

    /// Active mode, shared with the Present and Havok hooks.
    std::atomic<Mode> g_mode{Mode::Off};

    /// Set after the first real-time timestep is applied, so the log records
    /// one concrete stock/applied pair per mode or Leap window.
    std::atomic_bool g_timestepOverrideLogged{false};

    /// Leap monitor hook, installed once.
    safetyhook::InlineHook* g_leapMonitorHook = nullptr;

    /// Havok timestep mid-hook, installed once.
    safetyhook::MidHook* g_havokDtHook = nullptr;

    /// Set after the first hook installation attempt so the worker thread
    /// does not retry on every launch or mode change.
    bool g_hooksAttempted = false;

    /// Resolved engine raw-frame-delta global.
    float* g_rawDelta = nullptr;

    /// Tracks accepted Leap monitors and the post-catch window.
    LeapWindow g_leapWindow;

    /// Pacer state.
    LARGE_INTEGER g_frequency{};
    LARGE_INTEGER g_nextFrame{};
    long long g_frameTicks = 0;
    bool g_pacerReady = false;

    /// @brief Verifies bytes in the running module (signature guard).
    template <std::size_t Size> [[nodiscard]] bool HasSignature(std::uintptr_t address, const std::array<std::uint8_t, Size>& signature)
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return false;
        }

        const auto* bytes = reinterpret_cast<const std::uint8_t*>(module) + (address - kImageBase); // NOLINT(performance-no-int-to-ptr)
        return std::equal(signature.begin(), signature.end(), bytes);
    }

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

    /// @brief Chooses the timestep used by the Havok step.
    ///
    /// The stock value is the engine's rolling-average timestep clamped to
    /// [1/60, 0.05]. The real-time modes use the raw frame delta instead, so
    /// physics advances at the same real-time rate as animation and clip
    /// code. The 0.05 s ceiling mirrors FUN_004269B0.
    [[nodiscard]] float SelectPhysicsDelta(float stockDt)
    {
        if (g_rawDelta == nullptr)
        {
            return stockDt;
        }

        const float rawDelta = *g_rawDelta;
        if (!(rawDelta > 0.0F))
        {
            return stockDt;
        }

        return std::min(rawDelta, kMaxPhysicsDelta);
    }

    /// @brief Replaces the stock physics delta immediately before the DT store.
    ///
    /// At this instruction the computed delta is in XMM0 and the outgoing
    /// stack argument for the Havok step is at [ESP]. Both are replaced so
    /// the value stored at [PhysicWorld+0x808] and the stepped value agree.
    // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
    void OnHavokDtStore(safetyhook::Context& ctx)
    {
        const Mode mode = g_mode.load(std::memory_order_relaxed);
        if (mode != Mode::Leap && mode != Mode::Variable)
        {
            return;
        }

        if (mode == Mode::Leap && !g_leapWindow.IsActive(std::chrono::steady_clock::now()))
        {
            return;
        }

        const float stockDt = ctx.xmm0.f32[0];
        const float dt = SelectPhysicsDelta(stockDt);
        ctx.xmm0.f32[0] = dt;
        *reinterpret_cast<float*>(static_cast<std::uintptr_t>(ctx.esp)) = dt; // NOLINT(performance-no-int-to-ptr)

        if (!g_timestepOverrideLogged.exchange(true, std::memory_order_relaxed))
        {
            spdlog::info("[physics] timestep override active mode={} stock_dt={} applied_dt={}", AltairFix::Game::PhysicsFix::ToString(mode), stockDt, dt);
        }
    }

    /// @brief Tracks accepted Leap starts/ends while preserving the handler ABI.
    // NOLINTNEXTLINE(misc-const-correctness) - signature must match the game handler.
    void SAFETYHOOK_THISCALL HookLeapMonitor(void* monitor, void* event)
    {
        if (g_leapMonitorHook == nullptr)
        {
            return;
        }

        if (monitor == nullptr || event == nullptr)
        {
            g_leapMonitorHook->thiscall<void>(monitor, event);
            return;
        }

        const auto* monitorBytes = static_cast<const std::uint8_t*>(monitor);
        const auto* eventBytes = static_cast<const std::uint8_t*>(event);
        const std::uint32_t eventId = *reinterpret_cast<const std::uint32_t*>(eventBytes + kLeapEventIdOffset);
        const std::uint32_t state = *reinterpret_cast<const std::uint32_t*>(eventBytes + kLeapEventStateOffset);
        const std::uint8_t acceptedBefore = monitorBytes[kLeapAcceptedFlagOffset];

        g_leapMonitorHook->thiscall<void>(monitor, event);

        const std::uint8_t acceptedAfter = monitorBytes[kLeapAcceptedFlagOffset];
        const LeapTransition transition = ClassifyLeapTransition(eventId, state, acceptedBefore, acceptedAfter);
        if (transition == LeapTransition::None)
        {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (transition == LeapTransition::Start)
        {
            g_timestepOverrideLogged.store(false, std::memory_order_relaxed);
            g_leapWindow.Start(monitor, now, kLeapSafetyBound);
            spdlog::info("[physics] leap window opened monitor=0x{:X} active_monitors={} active={}",
                         reinterpret_cast<std::uintptr_t>(monitor),
                         g_leapWindow.ActiveCount(),
                         g_leapWindow.IsActive(now));
            return;
        }

        g_leapWindow.End(monitor, now, kLeapCatchHold);
        spdlog::info("[physics] leap window closing monitor=0x{:X} active_monitors={} active={} hold_ms={}",
                     reinterpret_cast<std::uintptr_t>(monitor),
                     g_leapWindow.ActiveCount(),
                     g_leapWindow.IsActive(now),
                     std::chrono::duration_cast<std::chrono::milliseconds>(kLeapCatchHold).count());
    }

    /// @brief Installs the Havok timestep mid-hook when the signature matches.
    void InstallHavokTimestepHook(HMODULE module)
    {
        if (!HasSignature(kHavokDtStoreAddress, kHavokDtStoreSignature))
        {
            spdlog::warn("[physics] Havok timestep hook skipped reason=signature-mismatch target=0x{:X}", kHavokDtStoreAddress);
            return;
        }

        auto* target = reinterpret_cast<std::uint8_t*>(module) + (kHavokDtStoreAddress - kImageBase); // NOLINT(performance-no-int-to-ptr)
        auto created = safetyhook::MidHook::create(target, &OnHavokDtStore);
        if (!created)
        {
            spdlog::warn("[physics] Havok timestep hook install failed target=0x{:X} safetyhook_error={}",
                         kHavokDtStoreAddress,
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[physics] Havok timestep hook install failed target=0x{:X} reason=out-of-memory", kHavokDtStoreAddress);
            return;
        }

        g_havokDtHook = hook;
        spdlog::info("[physics] Havok timestep hook installed target=0x{:X} t=+{}ms", kHavokDtStoreAddress, AltairFix::Logging::ElapsedMilliseconds());
    }

    /// @brief Installs the Leap event monitor hook when the signature matches.
    void InstallLeapMonitorHook(HMODULE module)
    {
        if (!HasSignature(kLeapMonitorAddress, kLeapMonitorSignature))
        {
            spdlog::warn("[physics] Leap monitor hook skipped reason=signature-mismatch target=0x{:X}", kLeapMonitorAddress);
            return;
        }

        auto* target = reinterpret_cast<std::uint8_t*>(module) + (kLeapMonitorAddress - kImageBase); // NOLINT(performance-no-int-to-ptr)
        auto created = safetyhook::InlineHook::create(target,
                                                      reinterpret_cast<void*>(&HookLeapMonitor),
                                                      safetyhook::InlineHook::StartDisabled); // NOLINT(performance-no-int-to-ptr)
        if (!created)
        {
            spdlog::warn("[physics] Leap monitor hook install failed target=0x{:X} safetyhook_error={}",
                         kLeapMonitorAddress,
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::InlineHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[physics] Leap monitor hook install failed target=0x{:X} reason=out-of-memory", kLeapMonitorAddress);
            return;
        }

        g_leapMonitorHook = hook;
        const auto enabled = g_leapMonitorHook->enable();
        if (!enabled)
        {
            spdlog::warn("[physics] Leap monitor hook enable failed target=0x{:X} safetyhook_error={}",
                         kLeapMonitorAddress,
                         static_cast<int>(enabled.error().type));
            delete g_leapMonitorHook;
            g_leapMonitorHook = nullptr;
            return;
        }

        spdlog::info("[physics] Leap monitor hook installed target=0x{:X} t=+{}ms", kLeapMonitorAddress, AltairFix::Logging::ElapsedMilliseconds());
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
        if (value == "leap")
        {
            return Mode::Leap;
        }
        if (value == "variable")
        {
            return Mode::Variable;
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
        case Mode::Leap:
            return "leap";
        case Mode::Variable:
            return "variable";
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

        g_leapWindow.Reset();
        g_timestepOverrideLogged.store(false, std::memory_order_relaxed);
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

    void InstallLeapHooks(Renderer renderer)
    {
        if (renderer != Renderer::Direct3D9)
        {
            spdlog::info("[physics] real-time timestep hooks skipped renderer={} reason=unsupported-renderer", GetRendererName(renderer));
            return;
        }

        if (g_hooksAttempted)
        {
            return;
        }
        g_hooksAttempted = true;

        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            spdlog::warn("[physics] real-time timestep hooks skipped reason=main-module-unavailable");
            return;
        }

        g_rawDelta = reinterpret_cast<float*>(reinterpret_cast<std::uintptr_t>(module) + (kRawDeltaAddress - kImageBase)); // NOLINT(performance-no-int-to-ptr)

        InstallHavokTimestepHook(module);
        InstallLeapMonitorHook(module);
    }

    void LogStatus()
    {
        spdlog::info("[physics] mode={} leap_monitor_hook={} havok_timestep_hook={} leap_active={}",
                     ToString(Current()),
                     g_leapMonitorHook != nullptr,
                     g_havokDtHook != nullptr,
                     g_leapWindow.IsActive(std::chrono::steady_clock::now()));
    }
} // namespace AltairFix::Game::PhysicsFix
