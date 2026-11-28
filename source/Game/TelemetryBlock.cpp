#include "Game/TelemetryBlock.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>
#include <winsock2.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <string_view>
#include <utility>

namespace
{
    using AltairFix::Game::Mode;

    /// Target used by the game's GameConnect settings request.
    constexpr std::string_view kGconnectHost = "gconnect.ubi.com";

    /// Preferred image base of the DX9 executable.
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// The game's /notracking flag (DAT_01a11974).
    constexpr std::uintptr_t kTrackingFlagAddress = 0x01A11974;

    /// `mov byte ptr [0x1A11974],1` in the command-line parser at 0x409FAC.
    constexpr std::uintptr_t kTrackingFlagSignatureAddress = 0x00409FAC;
    constexpr std::array<std::uint8_t, 7> kTrackingFlagSignature = {0xC6, 0x05, 0x74, 0x19, 0xA1, 0x01, 0x01};

    /// Inline hook on the Winsock resolver used by the game.
    safetyhook::InlineHook* g_hook = nullptr;

    /// Runtime mode.
    std::atomic<Mode> g_mode{Mode::Off};

    /// Ensures the first blocked lookup is logged once.
    std::atomic_bool g_blockReported{false};

    /// Original flag value and whether this module changed it.
    std::uint8_t g_originalTrackingFlag = 0;
    bool g_trackingFlagPatched = false;

    /// @brief Compares hostnames without regard to case or a trailing dot.
    [[nodiscard]] bool IsGconnectHost(const char* name)
    {
        if (name == nullptr)
        {
            return false;
        }

        std::string_view host(name);
        if (!host.empty() && host.back() == '.')
        {
            host.remove_suffix(1);
        }

        if (host.size() != kGconnectHost.size())
        {
            return false;
        }

        return std::equal(host.begin(),
                          host.end(),
                          kGconnectHost.begin(),
                          [](const char left, const char right)
                          { return std::tolower(static_cast<unsigned char>(left)) == std::tolower(static_cast<unsigned char>(right)); });
    }

    /// @brief Writes the game's /notracking flag, guarded by a code signature.
    void ApplyTrackingFlag(bool disable)
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return;
        }

        auto* moduleBase = reinterpret_cast<std::uint8_t*>(module);
        const auto* signature = moduleBase + (kTrackingFlagSignatureAddress - kImageBase);
        if (!std::equal(kTrackingFlagSignature.begin(), kTrackingFlagSignature.end(), signature))
        {
            spdlog::warn("[telemetry] /notracking flag skipped reason=signature-mismatch address=0x{:X}", reinterpret_cast<std::uintptr_t>(signature));
            return;
        }

        auto* flag = moduleBase + (kTrackingFlagAddress - kImageBase);
        if (!g_trackingFlagPatched)
        {
            g_originalTrackingFlag = *flag;
            g_trackingFlagPatched = true;
        }

        DWORD previousProtection = 0;
        if (VirtualProtect(flag, 1, PAGE_READWRITE, &previousProtection) == FALSE)
        {
            spdlog::warn("[telemetry] /notracking flag write failed win32=0x{:08X}", static_cast<std::uint32_t>(GetLastError()));
            return;
        }

        *flag = disable ? 1 : g_originalTrackingFlag;
        DWORD ignored = 0;
        VirtualProtect(flag, 1, previousProtection, &ignored);

        spdlog::info("[telemetry] /notracking flag set disabled={} original={}", disable, g_originalTrackingFlag);
    }

    /// @brief Fails only Game Connect lookups in DNS mode, forwarding everything else.
    struct hostent* WINAPI HookGethostbyname(const char* name)
    {
        if (g_mode.load(std::memory_order_relaxed) == Mode::Dns && IsGconnectHost(name))
        {
            WSASetLastError(WSAHOST_NOT_FOUND);
            if (!g_blockReported.exchange(true, std::memory_order_acq_rel))
            {
                spdlog::info("[telemetry] blocked lookup name={} t=+{}ms", kGconnectHost, AltairFix::Logging::ElapsedMilliseconds());
            }
            return nullptr;
        }

        return g_hook->stdcall<struct hostent*>(name);
    }
} // namespace

namespace AltairFix::Game
{
    Mode FromString(std::string_view value)
    {
        if (value == "dns")
        {
            return Mode::Dns;
        }
        if (value == "flag")
        {
            return Mode::Flag;
        }
        return Mode::Off;
    }

    std::string_view ToString(Mode mode)
    {
        switch (mode)
        {
        case Mode::Off:
            return "off";
        case Mode::Dns:
            return "dns";
        case Mode::Flag:
            return "flag";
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

        if (mode == Mode::Flag)
        {
            ApplyTrackingFlag(true);
        }
        else if (previous == Mode::Flag)
        {
            ApplyTrackingFlag(false);
        }

        spdlog::info("[telemetry] mode changed from={} to={}", ToString(previous), ToString(mode));
    }

    Mode Current()
    {
        return g_mode.load(std::memory_order_relaxed);
    }

    void InstallTelemetryBlock()
    {
        if (g_hook != nullptr)
        {
            return;
        }

        HMODULE winsock = GetModuleHandleW(L"ws2_32.dll");
        if (winsock == nullptr)
        {
            winsock = LoadLibraryW(L"ws2_32.dll");
        }
        if (winsock == nullptr)
        {
            spdlog::warn("[telemetry] gethostbyname hook skipped reason=ws2_32-unavailable");
            return;
        }

        FARPROC target = GetProcAddress(winsock, "gethostbyname");
        if (target == nullptr)
        {
            spdlog::warn("[telemetry] gethostbyname hook skipped reason=export-not-found");
            return;
        }

        auto created = safetyhook::InlineHook::create(target, reinterpret_cast<void*>(&HookGethostbyname), safetyhook::InlineHook::StartDisabled);
        if (!created)
        {
            spdlog::warn("[telemetry] gethostbyname hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::InlineHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[telemetry] gethostbyname hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        g_hook = hook;
        const auto enabled = g_hook->enable();
        if (!enabled)
        {
            spdlog::warn("[telemetry] gethostbyname hook enable failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(enabled.error().type));
            delete g_hook;
            g_hook = nullptr;
            return;
        }

        spdlog::info("[telemetry] gethostbyname hook installed target=0x{:X} mode={} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(target),
                     ToString(Current()),
                     AltairFix::Logging::ElapsedMilliseconds());
    }
} // namespace AltairFix::Game
