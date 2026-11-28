#include "Game/IntroSkip.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <utility>

namespace
{
    /// Preferred image base of the DX9 executable.
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// The startup-video check at 0x40548F: `cmp [0x1A11285],bl; jne ...`.
    constexpr std::uintptr_t kIntroCheckAddress = 0x0040548F;
    constexpr std::array<std::uint8_t, 8> kIntroCheckSignature = {0x38, 0x1D, 0x85, 0x12, 0xA1, 0x01, 0x75, 0x0C};

    /// Options flag set by /nobink: 1 skips the startup .bik list.
    constexpr std::uintptr_t kSkipIntroFlagAddress = 0x01A11285;

    /// Runtime toggle and saved original byte.
    std::atomic_bool g_enabled{false};
    std::uint8_t g_originalFlag = 0;
    bool g_savedFlag = false;

    /// MidHook at the startup-video decision, installed from a worker thread.
    safetyhook::MidHook* g_hook = nullptr;

    /// @brief Verifies the game code that owns the patched global.
    [[nodiscard]] bool HasSignature(std::uintptr_t address, const auto& signature)
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return false;
        }

        const auto* bytes = reinterpret_cast<const std::uint8_t*>(module) + (address - kImageBase);
        return std::equal(signature.begin(), signature.end(), bytes);
    }

    /// @brief Writes one byte, preserving the original value for later restore.
    void WriteFlag(std::uint8_t value)
    {
        auto* target = reinterpret_cast<std::uint8_t*>(kSkipIntroFlagAddress); // NOLINT(performance-no-int-to-ptr)
        DWORD previousProtection = 0;
        if (VirtualProtect(target, 1, PAGE_READWRITE, &previousProtection) == FALSE)
        {
            return;
        }

        if (!g_savedFlag)
        {
            g_originalFlag = *target; // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
            g_savedFlag = true;
        }

        *target = value; // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        DWORD ignored = 0;
        VirtualProtect(target, 1, previousProtection, &ignored);
    }

    /// @brief Applies the flag immediately before the game checks the video list.
    // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
    void OnIntroCheck(safetyhook::Context& /*ctx*/)
    {
        if (g_enabled.load(std::memory_order_relaxed))
        {
            WriteFlag(1);
        }
    }
} // namespace

namespace AltairFix::Game::IntroSkip
{
    void SetEnabled(bool enabled)
    {
        const bool previous = g_enabled.exchange(enabled, std::memory_order_acq_rel);
        if (previous == enabled)
        {
            return;
        }

        if (!enabled)
        {
            if (g_savedFlag)
            {
                WriteFlag(g_originalFlag);
            }
            return;
        }

        if (HasSignature(kIntroCheckAddress, kIntroCheckSignature))
        {
            WriteFlag(1);
        }
    }

    bool IsEnabled()
    {
        return g_enabled.load(std::memory_order_relaxed);
    }

    void InstallIntroSkip()
    {
        if (g_hook != nullptr || !HasSignature(kIntroCheckAddress, kIntroCheckSignature))
        {
            return;
        }

        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return;
        }

        auto* target = reinterpret_cast<std::uint8_t*>(module) + (kIntroCheckAddress - kImageBase);
        auto created = safetyhook::MidHook::create(static_cast<void*>(target), &OnIntroCheck);
        if (!created)
        {
            spdlog::warn("[intro] startup hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[intro] startup hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        g_hook = hook;
        spdlog::info("[intro] startup hook installed target=0x{:X} enabled={} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(target),
                     IsEnabled(),
                     Logging::ElapsedMilliseconds());
    }

    void LogStatus()
    {
        spdlog::info("[intro] skip enabled={} flag_address=0x{:X}", IsEnabled(), kSkipIntroFlagAddress);
    }
} // namespace AltairFix::Game::IntroSkip
