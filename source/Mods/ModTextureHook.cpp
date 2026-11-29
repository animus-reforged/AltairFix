#include "Mods/ModTextureHook.h"

#include "Logging/Logging.h"
#include "Mods/ModLoader.h"
#include "Paths/Paths.h"

#include <spdlog/spdlog.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <d3d9.h>
#include <windows.h>

namespace AltairFix::Game::ModTextureHook
{
    namespace
    {
        /// IDirect3DDevice9::SetTexture is vtable slot 65 (IUnknown occupies 0-2).
        constexpr std::size_t SET_TEXTURE_VTABLE_INDEX = 65;

        /// Hook lives for the process lifetime.
        safetyhook::MidHook* g_hook = nullptr;

        /// @brief Rewrites the texture argument of every DX9 SetTexture call.
        ///
        /// A MidHook on the d3d9.dll function sees calls from all devices and
        /// wrappers, unlike a single vtable patch which can miss proxy objects.
        /// The game's device wrapper passes four stack arguments, with the
        /// texture pointer in the third slot after the return address.
        // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
        void OnSetTexture(safetyhook::Context& ctx)
        {
            // The game calls IDirect3DDevice9::SetTexture with three stdcall
            // arguments (device, stage, texture), so the texture pointer is
            // the third stack slot after the return address.
            // NOLINTNEXTLINE(performance-no-int-to-ptr) - safetyhook exposes esp as an integer
            auto* const slot = reinterpret_cast<IDirect3DBaseTexture9**>(ctx.esp + (3U * sizeof(std::uintptr_t)));
            IDirect3DBaseTexture9* const original = *slot;
            if (original == nullptr)
            {
                return;
            }

            IDirect3DBaseTexture9* const replacement = ModLoader::ResolveTexture(original);
            if (replacement != original)
            {
                *slot = replacement;
            }
        }
    } // namespace

    void Install(IDirect3DDevice9* device)
    {
        if (g_hook != nullptr || device == nullptr)
        {
            return;
        }

        void* const* const vtable = *reinterpret_cast<void***>(device);
        if (vtable == nullptr || vtable[SET_TEXTURE_VTABLE_INDEX] == nullptr)
        {
            spdlog::warn("[mods] texture hook skipped reason=invalid-vtable");
            return;
        }

        void* const target = vtable[SET_TEXTURE_VTABLE_INDEX];
        auto created = safetyhook::MidHook::create(target, &OnSetTexture);
        if (!created)
        {
            spdlog::warn("[mods] texture hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        g_hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
        if (g_hook == nullptr)
        {
            spdlog::warn("[mods] texture hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        HMODULE owner = nullptr;
        std::array<wchar_t, MAX_PATH> modulePath{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(target),
                               &owner) != FALSE &&
            owner != nullptr)
        {
            GetModuleFileNameW(owner, modulePath.data(), static_cast<DWORD>(modulePath.size()));
        }
        spdlog::info("[mods] texture hook installed target=0x{:X} module={} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(target),
                     Paths::ToUtf8(modulePath.data()),
                     Logging::ElapsedMilliseconds());
    }

    void Shutdown()
    {
        if (g_hook == nullptr)
        {
            return;
        }
        [[maybe_unused]] const auto disabled = g_hook->disable();
        delete g_hook;
        g_hook = nullptr;
    }
} // namespace AltairFix::Game::ModTextureHook
