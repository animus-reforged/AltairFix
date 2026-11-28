#include "Game/WindowedDevice.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <utility>

namespace
{
    /// Preferred image base of the DX9 executable.
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// FUN_009d90a0 in the DX9 build: `mov al,1; ret`.
    constexpr std::uintptr_t kSignatureAddress = 0x009D90A0;

    /// Address of the `ret` instruction, where AL can be changed before returning.
    constexpr std::uintptr_t kReturnAddress = 0x009D90A2;

    /// Byte pattern checked before touching the getter.
    constexpr std::array<std::uint8_t, 3> kFullscreenGetterSignature = {0xB0, 0x01, 0xC3};

    /// Hook stays allocated for the process lifetime.
    safetyhook::MidHook* g_hook = nullptr;

    /// @brief Makes the getter report windowed to all of its callers.
    // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
    void OnFullscreenGetter(safetyhook::Context& ctx)
    {
        ctx.eax = 0;
    }
} // namespace

namespace AltairFix::Game
{
    void InstallWindowedDeviceHook(Renderer renderer)
    {
        if (g_hook != nullptr)
        {
            return;
        }

        if (renderer != Renderer::Direct3D9)
        {
            spdlog::debug("[display] windowed device hook skipped renderer={} reason=dx9-only", GetRendererName(renderer));
            return;
        }

        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            spdlog::warn("[display] windowed device hook skipped reason=main-module-unavailable");
            return;
        }

        auto* moduleBase = reinterpret_cast<std::uint8_t*>(module);
        const auto* signature = moduleBase + (kSignatureAddress - kImageBase);
        if (!std::equal(kFullscreenGetterSignature.begin(), kFullscreenGetterSignature.end(), signature))
        {
            spdlog::warn("[display] windowed device hook skipped reason=signature-mismatch address=0x{:X} module_base=0x{:X}",
                         reinterpret_cast<std::uintptr_t>(signature),
                         reinterpret_cast<std::uintptr_t>(moduleBase));
            return;
        }

        auto* target = moduleBase + (kReturnAddress - kImageBase);
        auto created = safetyhook::MidHook::create(static_cast<void*>(target), &OnFullscreenGetter);
        if (!created)
        {
            spdlog::warn("[display] windowed device hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[display] windowed device hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        g_hook = hook;
        spdlog::info("[display] windowed device hook installed getter=0x{:X} target=0x{:X} module_base=0x{:X} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(signature),
                     reinterpret_cast<std::uintptr_t>(target),
                     reinterpret_cast<std::uintptr_t>(moduleBase),
                     AltairFix::Logging::ElapsedMilliseconds());
    }

    bool IsWindowedDeviceHookInstalled()
    {
        return g_hook != nullptr;
    }
} // namespace AltairFix::Game
