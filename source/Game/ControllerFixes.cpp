#include "Game/ControllerFixes.h"

#include "Logging/Logging.h"
#include "UI/Overlay.h"

#include <spdlog/spdlog.h>
#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <safetyhook.hpp>
#include <utility>

namespace
{
    using AltairFix::Game::ControllerFixes::IsHotplugEnabled;
    using AltairFix::Game::ControllerFixes::IsXInputEnabled;

    /// Preferred image base of the DX9 executable.
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// PadManager singleton and its tri-pointer layout.
    constexpr std::uintptr_t kPadManagerAddress = 0x01A1E1E8;
    constexpr std::uintptr_t kGameArenaAddress = 0x01A1E680;
    constexpr std::uintptr_t kPadProxyOffset = 0x04;
    constexpr std::uintptr_t kPadProxySlotsOffset = 0x50C;
    constexpr std::uintptr_t kPadSlotSize = 0x218;
    constexpr int kFirstControllerSlot = 4;
    constexpr int kControllerSlots = 4;

    /// PadXenon vftable and its stored XInput port.
    constexpr std::uintptr_t kPadXenonVtable = 0x016B18AC;
    constexpr std::uintptr_t kPadPortOffset = 0x500;

    /// PadProxyPC::Update entry: `push esi; mov esi,ecx; mov eax,[esi+0x504]`.
    constexpr std::uintptr_t kPadUpdateAddress = 0x00909C90;
    constexpr std::array<std::uint8_t, 9> kPadUpdateSignature = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x04, 0x05, 0x00, 0x00};

    /// PadProxyPC::Update tail, immediately before it tail-calls the button
    /// timestamp helper: `mov ecx,esi; pop esi; jmp FUN_0093f990`. At this
    /// point ECX is the pad proxy again and every pad has been polled into
    /// the proxy state, so clearing that state here hides this frame's input
    /// from the rest of the game while still draining the devices.
    constexpr std::uintptr_t kPadUpdateTailSignatureAddress = 0x00909E45;
    constexpr std::uintptr_t kPadUpdateTailAddress = 0x00909E48;
    constexpr std::array<std::uint8_t, 8> kPadUpdateTailSignature = {0x8B, 0xCE, 0x5E, 0xE9, 0x43, 0x5B, 0x03, 0x00};

    /// scimitar::MouseKeyboardPadEmulator vftable. Only this pad has the
    /// extended mouse-state fields below; other pads are smaller.
    constexpr std::uintptr_t kMouseKeyboardPadVtable = 0x016B1314;

    /// Normalized cursor position globals written by the game's cursor poll
    /// (FUN_00403e90) and read directly by the camera code. Zero is screen
    /// centre, so this parks the camera instead of following the overlay
    /// cursor.
    constexpr std::uintptr_t kCursorAxisXAddress = 0x01A0EF1C;
    constexpr std::uintptr_t kCursorAxisYAddress = 0x01A0EF20;

    /// Input state shared by every pad and by the pad proxy itself. The
    /// proxy copies the active pad's fields at these offsets verbatim.
    constexpr std::size_t kPadButtonsOffset = 0x08; // Previous + current button bytes.
    constexpr std::size_t kPadButtonsSize = 0x20;
    constexpr std::size_t kPadButtonFloatsOffset = 0xB8; // Buttons as 0.0/1.0 floats.
    constexpr std::size_t kPadButtonFloatsSize = 0x40;
    constexpr std::size_t kPadAxesOffset = 0x100; // Analog axes, right stick last.
    constexpr std::size_t kPadAxesSize = 0x20;

    /// MouseKeyboardPadEmulator-only state: the DirectInput wheel delta
    /// copied out of the mouse state, current and previous DirectInput mouse
    /// state, its accumulated float/flag pair, and the button edge flags the
    /// camera code checks. The edge block ends before the acquired flag at
    /// +0x21F8A, which must survive.
    constexpr std::size_t kMouseWheelOffset = 0x21D48;
    constexpr std::size_t kMouseWheelSize = 0x04;
    constexpr std::size_t kMouseStateOffset = 0x21D58;
    constexpr std::size_t kMouseStateSize = 0x14;
    constexpr std::size_t kMousePreviousStateOffset = 0x21D6C;
    constexpr std::size_t kMouseFloatOffset = 0x21D50;
    constexpr std::size_t kMouseFloatSize = 0x05;
    constexpr std::size_t kMouseButtonEdgeOffset = 0x21F80;
    constexpr std::size_t kMouseButtonEdgeSize = 0x0A;

    /// Game-side allocator helpers used by the startup device-enumeration path.
    constexpr std::uintptr_t kAllocateArenaAddress = 0x00924070;
    constexpr std::uintptr_t kAllocateObjectAddress = 0x007A4510;
    constexpr std::uintptr_t kPadXenonCtorAddress = 0x009161A0;
    constexpr std::uintptr_t kAddPadAddress = 0x0090B2F0;
    constexpr std::uintptr_t kRemovePadAddress = 0x00916440;
    constexpr std::uintptr_t kSetActivePadAddress = 0x00909760;
    constexpr std::size_t kPadXenonSize = 0x520;

    using AllocateArenaFn = void*(__cdecl*)(std::size_t, std::size_t, void*);
    using AllocateObjectFn = void*(__cdecl*)(int, std::size_t, void*, const void*, const char*, const char*, std::uint32_t, const char*);
    using PadXenonCtorFn = void(SAFETYHOOK_THISCALL*)(void*, std::uint32_t);
    using AddPadFn = bool(SAFETYHOOK_THISCALL*)(void*, void*, int, const wchar_t*, short, short);
    using RemovePadFn = void(__cdecl*)(void*, int, int);
    using SetActivePadFn = void(SAFETYHOOK_THISCALL*)(void*, std::uint32_t);
    using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

    /// Runtime toggles.
    std::atomic_bool g_xinputEnabled{false};
    std::atomic_bool g_hotplugEnabled{false};
    std::atomic_bool g_ps3Controls{false};

    /// MidHook on PadProxyPC::Update, installed once.
    safetyhook::MidHook* g_hook = nullptr;

    /// MidHook on the PadProxyPC::Update tail, installed once.
    safetyhook::MidHook* g_padUpdateTailHook = nullptr;

    /// MouseKeyboardPadEmulator vftable rebased onto the loaded module.
    /// Zero until Install runs, which never matches a real pad.
    std::uintptr_t g_mouseKeyboardPadVtable = 0;

    /// Pad proxy remembered from the hook or resolved from the manager.
    void* g_padProxy = nullptr;

    /// Pads created by this mod, indexed by XInput port.
    std::array<void*, kControllerSlots> g_addedPads{};

    /// Lazily resolved XInput import.
    XInputGetStateFn g_getState = nullptr;
    bool g_xinputLoaded = false;

    /// PS3-style swaps: trigger/bumper booleans and their analog float fields.
    struct PatchSite
    {
        std::uintptr_t address;
        std::uint32_t original;
        std::uint32_t patched;
        int size;
    };

    constexpr std::array<PatchSite, 8> kPs3Sites = {
        {
            {.address = 0x0098CF9A, .original = 0x22, .patched = 0x23, .size = 1}, // LT bool -> LB
            {.address = 0x0098CFB7, .original = 0x24, .patched = 0x25, .size = 1}, // RT bool -> RB
            {.address = 0x0098D063, .original = 0x23, .patched = 0x22, .size = 1}, // LB bool -> LT
            {.address = 0x0098D066, .original = 0x25, .patched = 0x24, .size = 1}, // RB bool -> RT
            {.address = 0x0098D032, .original = 0xE0, .patched = 0xE4, .size = 4}, // LT float -> LB
            {.address = 0x0098D05A, .original = 0xE8, .patched = 0xEC, .size = 4}, // RT float -> RB
            {.address = 0x0098D07F, .original = 0xE4, .patched = 0xE0, .size = 4}, // LB float -> LT
            {.address = 0x0098D096, .original = 0xEC, .patched = 0xE8, .size = 4}, // RB float -> RT
        },
    };

    /// @brief Returns the PadProxyPC from the game's manager singleton.
    [[nodiscard]] void* ResolvePadProxy()
    {
        if (g_padProxy != nullptr)
        {
            return g_padProxy;
        }

        auto* manager = *reinterpret_cast<void**>(kPadManagerAddress); // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
        if (manager == nullptr)
        {
            return nullptr;
        }

        void* const* const trio = *reinterpret_cast<void***>(static_cast<std::uint8_t*>(manager) + kPadProxyOffset);
        if (trio == nullptr)
        {
            return nullptr;
        }

        g_padProxy = trio[1];
        return g_padProxy;
    }

    /// @brief Returns the pad pointer in one of the controller slots.
    [[nodiscard]] void* SlotPad(void* proxy, int slot)
    {
        auto* address = static_cast<std::uint8_t*>(proxy) + kPadProxySlotsOffset + (static_cast<std::size_t>(slot) * kPadSlotSize);
        return *reinterpret_cast<void**>(address);
    }

    /// @brief Loads XInputGetState once.
    [[nodiscard]] bool EnsureXInput()
    {
        if (g_getState != nullptr)
        {
            return true;
        }
        if (g_xinputLoaded)
        {
            return false;
        }

        g_xinputLoaded = true;
        HMODULE module = LoadLibraryW(L"XINPUT1_3.dll");
        if (module != nullptr)
        {
            g_getState = reinterpret_cast<XInputGetStateFn>(GetProcAddress(module, "XInputGetState"));
        }

        if (g_getState == nullptr)
        {
            spdlog::warn("[input] XInputGetState unavailable");
        }
        return g_getState != nullptr;
    }

    /// @brief Adds one controller pad per connected XInput port.
    /// @brief Returns whether a PadXenon for this port already exists.
    [[nodiscard]] bool HasControllerPad(void* proxy, DWORD port)
    {
        for (int slot = kFirstControllerSlot; slot < kFirstControllerSlot + kControllerSlots; ++slot)
        {
            void* pad = SlotPad(proxy, slot);
            if (pad == nullptr)
            {
                continue;
            }

            const auto vtable = *reinterpret_cast<std::uintptr_t*>(pad);
            const auto padPort = *reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(pad) + kPadPortOffset);
            if (vtable == kPadXenonVtable && padPort == port)
            {
                return true;
            }
        }
        return false;
    }

    /// @brief Returns the first empty controller slot, or -1 when full.
    [[nodiscard]] int FindFreeControllerSlot(void* proxy)
    {
        for (int slot = kFirstControllerSlot; slot < kFirstControllerSlot + kControllerSlots; ++slot)
        {
            if (SlotPad(proxy, slot) == nullptr)
            {
                return slot;
            }
        }
        return -1;
    }

    /// @brief Creates one PadXenon through the game's allocator and registers it.
    void AddControllerPad(void* proxy, DWORD port, int slot)
    {
        auto* arena = *reinterpret_cast<void**>(kGameArenaAddress); // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
        const auto allocateArena = reinterpret_cast<AllocateArenaFn>(kAllocateArenaAddress);    // NOLINT(performance-no-int-to-ptr)
        const auto allocateObject = reinterpret_cast<AllocateObjectFn>(kAllocateObjectAddress); // NOLINT(performance-no-int-to-ptr)
        const auto construct = reinterpret_cast<PadXenonCtorFn>(kPadXenonCtorAddress);          // NOLINT(performance-no-int-to-ptr)
        const auto addPad = reinterpret_cast<AddPadFn>(kAddPadAddress);                         // NOLINT(performance-no-int-to-ptr)
        const auto removePad = reinterpret_cast<RemovePadFn>(kRemovePadAddress);                // NOLINT(performance-no-int-to-ptr)

        void* raw = allocateArena(kPadXenonSize, 0x10, arena);
        if (raw == nullptr)
        {
            return;
        }

        void* pad = allocateObject(2, kPadXenonSize, raw, nullptr, nullptr, nullptr, 0, nullptr);
        if (pad == nullptr)
        {
            return;
        }

        construct(pad, port);
        if (!addPad(proxy, pad, 2, L"XInput Controller", 0, 0))
        {
            removePad(pad, 0, 0);
            return;
        }

        g_addedPads[port] = pad;
        spdlog::info("[input] added XInput pad port={} slot={}", port, slot);
    }

    void ScanControllers()
    {
        if (!IsXInputEnabled() || !EnsureXInput())
        {
            return;
        }

        void* proxy = ResolvePadProxy();
        if (proxy == nullptr)
        {
            return;
        }

        for (DWORD port = 0; port < static_cast<DWORD>(kControllerSlots); ++port)
        {
            XINPUT_STATE state{};
            if (g_getState(port, &state) != ERROR_SUCCESS)
            {
                continue;
            }
            if (HasControllerPad(proxy, port) || g_addedPads[port] != nullptr)
            {
                continue;
            }

            const int slot = FindFreeControllerSlot(proxy);
            if (slot < 0)
            {
                break;
            }

            AddControllerPad(proxy, port, slot);
        }
    }

    /// @brief Destroys pads created by this mod and clears their slots.
    void RemoveControllers()
    {
        void* proxy = ResolvePadProxy();
        const auto removePad = reinterpret_cast<RemovePadFn>(kRemovePadAddress);          // NOLINT(performance-no-int-to-ptr)
        const auto setActivePad = reinterpret_cast<SetActivePadFn>(kSetActivePadAddress); // NOLINT(performance-no-int-to-ptr)

        for (DWORD port = 0; port < static_cast<DWORD>(kControllerSlots); ++port)
        {
            void* pad = g_addedPads[port];
            if (pad == nullptr)
            {
                continue;
            }

            g_addedPads[port] = nullptr;
            if (proxy != nullptr)
            {
                for (int slot = kFirstControllerSlot; slot < kFirstControllerSlot + kControllerSlots; ++slot)
                {
                    auto* address = static_cast<std::uint8_t*>(proxy) + kPadProxySlotsOffset + (static_cast<std::size_t>(slot) * kPadSlotSize);
                    if (*reinterpret_cast<void**>(address) == pad)
                    {
                        const auto active = *reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(proxy) + 0x504);
                        if (std::cmp_equal(active, static_cast<std::uint32_t>(slot)))
                        {
                            setActivePad(proxy, 0);
                        }
                        *reinterpret_cast<void**>(address) = nullptr;
                        break;
                    }
                }
            }

            removePad(pad, 0, 0);
            spdlog::info("[input] removed XInput pad port={}", port);
        }
    }

    /// @brief Applies or restores the PS3 trigger/bumper swaps.
    void ApplyPs3(bool enable)
    {
        bool reportedMismatch = false;
        for (const PatchSite& site : kPs3Sites)
        {
            auto* target = reinterpret_cast<void*>(site.address); // NOLINT(performance-no-int-to-ptr)
            std::uint32_t current = 0;
            if (site.size == 1)
            {
                current = *reinterpret_cast<const std::uint8_t*>(target);
            }
            else
            {
                current = *reinterpret_cast<const std::uint32_t*>(target);
            }

            if (current != site.original && current != site.patched)
            {
                if (!reportedMismatch)
                {
                    spdlog::warn("[input] PS3 control patch skipped reason=signature-mismatch address=0x{:X}", site.address);
                    reportedMismatch = true;
                }
                continue;
            }

            const std::uint32_t value = enable ? site.patched : site.original;
            DWORD previousProtection = 0;
            if (VirtualProtect(target, static_cast<std::size_t>(site.size), PAGE_READWRITE, &previousProtection) == FALSE)
            {
                continue;
            }

            if (site.size == 1)
            {
                *reinterpret_cast<std::uint8_t*>(target) = static_cast<std::uint8_t>(value);
            }
            else
            {
                *reinterpret_cast<std::uint32_t*>(target) = value;
            }

            DWORD ignored = 0;
            VirtualProtect(target, static_cast<std::size_t>(site.size), previousProtection, &ignored);
        }
    }

    /// @brief Called every frame by the PadProxyPC::Update hook.
    // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
    void OnPadUpdate(safetyhook::Context& ctx)
    {
        g_padProxy = reinterpret_cast<void*>(ctx.ecx); // NOLINT(performance-no-int-to-ptr)
        if (IsHotplugEnabled())
        {
            ScanControllers();
        }
    }

    /// @brief Zeroes one pad's consumed input state at the given base.
    ///
    /// Applies to a pad object and to the pad proxy, which copies the active
    /// pad's state into the same offsets. Previous-state fields are cleared
    /// too so no stale press or axis survives into the next frame.
    void ClearPadInputState(void* pad)
    {
        if (pad == nullptr)
        {
            return;
        }

        auto* const base = static_cast<std::uint8_t*>(pad);
        std::memset(base + kPadButtonsOffset, 0, kPadButtonsSize);
        std::memset(base + kPadButtonFloatsOffset, 0, kPadButtonFloatsSize);
        std::memset(base + kPadAxesOffset, 0, kPadAxesSize);
    }

    /// @brief Zeroes a MouseKeyboardPadEmulator's pad state and mouse state.
    void ClearMouseKeyboardPadState(void* pad)
    {
        ClearPadInputState(pad);

        auto* const base = static_cast<std::uint8_t*>(pad);
        std::memset(base + kMouseWheelOffset, 0, kMouseWheelSize);
        std::memset(base + kMouseStateOffset, 0, kMouseStateSize);
        std::memset(base + kMousePreviousStateOffset, 0, kMouseStateSize);
        std::memset(base + kMouseFloatOffset, 0, kMouseFloatSize);
        std::memset(base + kMouseButtonEdgeOffset, 0, kMouseButtonEdgeSize);
    }

    /// @brief Blocks game input while the overlay is visible.
    ///
    /// The subclassed window procedure only stops Win32 messages. The game
    /// also polls the mouse and keyboard through DirectInput and reads the
    /// cursor position directly for its camera, so input kept flowing into
    /// the game (most visibly, mouse movement rotating the camera) with the
    /// overlay open. This runs at the end of PadProxyPC::Update, after every
    /// pad was polled and copied into the proxy, so clearing the state here
    /// drains the devices every frame: nothing accumulates, and closing the
    /// overlay does not replay movement made while it was open.
    // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
    void OnPadUpdateTail(safetyhook::Context& ctx)
    {
        auto* proxy = reinterpret_cast<void*>(ctx.ecx); // NOLINT(performance-no-int-to-ptr)
        if (proxy == nullptr || !AltairFix::UI::Overlay::IsVisible())
        {
            return;
        }

        ClearPadInputState(proxy);

        // Mirror PadProxyPC::Update: the active pad is the indexed slot, or
        // slot 0 when the index is out of range.
        const auto* proxyBytes = static_cast<const std::uint8_t*>(proxy);
        const auto activeIndex =
            *reinterpret_cast<const std::uint32_t*>(proxyBytes + 0x504); // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
        const int slot = activeIndex < static_cast<std::uint32_t>(kFirstControllerSlot) ? static_cast<int>(activeIndex) : 0;
        void* pad = SlotPad(proxy, slot);
        if (pad != nullptr)
        {
            const auto vtable = *reinterpret_cast<const std::uintptr_t*>(pad); // NOLINT(performance-no-int-to-ptr)
            if (g_mouseKeyboardPadVtable != 0 && vtable == g_mouseKeyboardPadVtable)
            {
                ClearMouseKeyboardPadState(pad);
            }
            else
            {
                ClearPadInputState(pad);
            }
        }

        // The camera also offsets itself by the normalized cursor position,
        // bypassing the pad state entirely. Park it at screen centre while
        // the overlay owns the cursor.
        *reinterpret_cast<float*>(kCursorAxisXAddress) = 0.0F; // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
        *reinterpret_cast<float*>(kCursorAxisYAddress) = 0.0F; // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
    }

    /// @brief Installs the PadProxyPC::Update tail hook used to block input.
    void InstallPadUpdateTailHook(std::uint8_t* moduleBase)
    {
        if (g_padUpdateTailHook != nullptr)
        {
            return;
        }

        const auto* signature = moduleBase + (kPadUpdateTailSignatureAddress - kImageBase);
        if (!std::equal(kPadUpdateTailSignature.begin(), kPadUpdateTailSignature.end(), signature))
        {
            spdlog::warn("[input] pad update tail hook skipped reason=signature-mismatch address=0x{:X}", reinterpret_cast<std::uintptr_t>(signature));
            return;
        }

        auto* target = moduleBase + (kPadUpdateTailAddress - kImageBase);
        auto created = safetyhook::MidHook::create(static_cast<void*>(target), &OnPadUpdateTail);
        if (!created)
        {
            spdlog::warn("[input] pad update tail hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[input] pad update tail hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        g_padUpdateTailHook = hook;
        g_mouseKeyboardPadVtable = reinterpret_cast<std::uintptr_t>(moduleBase) + (kMouseKeyboardPadVtable - kImageBase);
        spdlog::info("[input] pad update tail hook installed target=0x{:X} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(target),
                     AltairFix::Logging::ElapsedMilliseconds());
    }
} // namespace

namespace AltairFix::Game::ControllerFixes
{
    void SetXInputEnabled(bool enabled)
    {
        const bool previous = g_xinputEnabled.exchange(enabled, std::memory_order_acq_rel);
        if (previous == enabled)
        {
            return;
        }

        if (enabled)
        {
            ScanControllers();
        }
        else
        {
            RemoveControllers();
        }
        spdlog::info("[input] XInput controllers enabled={}", enabled);
    }

    bool IsXInputEnabled()
    {
        return g_xinputEnabled.load(std::memory_order_relaxed);
    }

    void SetHotplugEnabled(bool enabled)
    {
        const bool previous = g_hotplugEnabled.exchange(enabled, std::memory_order_acq_rel);
        if (previous == enabled)
        {
            return;
        }

        if (enabled)
        {
            ScanControllers();
        }
        spdlog::info("[input] controller hotplug enabled={}", enabled);
    }

    bool IsHotplugEnabled()
    {
        return g_hotplugEnabled.load(std::memory_order_relaxed);
    }

    void SetPs3Controls(bool enabled)
    {
        const bool previous = g_ps3Controls.exchange(enabled, std::memory_order_acq_rel);
        if (previous == enabled)
        {
            return;
        }

        ApplyPs3(enabled);
        spdlog::info("[input] PS3 controls enabled={}", enabled);
    }

    bool IsPs3Controls()
    {
        return g_ps3Controls.load(std::memory_order_relaxed);
    }

    void Install()
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return;
        }

        auto* const moduleBase = reinterpret_cast<std::uint8_t*>(module);

        if (g_hook == nullptr)
        {
            const auto* signature = moduleBase + (kPadUpdateAddress - kImageBase);
            if (!std::equal(kPadUpdateSignature.begin(), kPadUpdateSignature.end(), signature))
            {
                spdlog::warn("[input] pad update hook skipped reason=signature-mismatch address=0x{:X}", reinterpret_cast<std::uintptr_t>(signature));
            }
            else
            {
                auto* target = moduleBase + (kPadUpdateAddress - kImageBase);
                auto created = safetyhook::MidHook::create(static_cast<void*>(target), &OnPadUpdate);
                if (!created)
                {
                    spdlog::warn("[input] pad update hook install failed target=0x{:X} safetyhook_error={}",
                                 reinterpret_cast<std::uintptr_t>(target),
                                 static_cast<int>(created.error().type));
                }
                else
                {
                    auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
                    if (hook == nullptr)
                    {
                        spdlog::warn("[input] pad update hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
                    }
                    else
                    {
                        g_hook = hook;
                        spdlog::info("[input] pad update hook installed target=0x{:X} t=+{}ms",
                                     reinterpret_cast<std::uintptr_t>(target),
                                     AltairFix::Logging::ElapsedMilliseconds());
                    }
                }
            }
        }

        // Independent of the hotplug entry hook above: this one blocks game
        // input while the overlay is visible.
        InstallPadUpdateTailHook(moduleBase);
    }

    void LogStatus()
    {
        spdlog::info("[input] xinput={} hotplug={} ps3_controls={}", IsXInputEnabled(), IsHotplugEnabled(), IsPs3Controls());
    }
} // namespace AltairFix::Game::ControllerFixes
