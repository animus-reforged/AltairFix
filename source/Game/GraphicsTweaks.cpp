#include "Game/GraphicsTweaks.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace
{
    /// Display-options singleton and mirrored UI/engine field offsets.
    constexpr std::uintptr_t kOptions = 0x01A257B8;
    constexpr std::uintptr_t kShadowDistanceUi = 0x2C;
    constexpr std::uintptr_t kShadowDistanceEngine = 0x68;
    constexpr std::uintptr_t kShadowSizeUi = 0x30;
    constexpr std::uintptr_t kShadowSizeEngine = 0x6C;
    constexpr std::uintptr_t kMsaaUi = 0x38;
    constexpr std::uintptr_t kMsaaEngine = 0x74;
    constexpr std::uintptr_t kDistanceLodUi = 0x3C;
    constexpr std::uintptr_t kDistanceLodEngine = 0x78;
    constexpr std::uintptr_t kCullSmallUi = 0x44;
    constexpr std::uintptr_t kCullSmallEngine = 0x80;
    constexpr std::uintptr_t kCullMediumUi = 0x48;
    constexpr std::uintptr_t kCullMediumEngine = 0x84;

    /// INI loader immediate patches: {address of immediate, original, raised}.
    struct DwordPatch
    {
        std::uintptr_t address;
        std::uint32_t original;
        std::uint32_t patched;
    };

    /// `83 F8 imm8` comparison immediates use a single byte.
    struct ByteImmediatePatch
    {
        std::uintptr_t address;
        std::uint8_t original;
        std::uint8_t patched;
    };

    constexpr ByteImmediatePatch kDistanceLodPatchLow{.address = 0x009D9840, .original = 5, .patched = 8};
    constexpr DwordPatch kDistanceLodPatchHigh{.address = 0x009D9844, .original = 5, .patched = 8};
    constexpr DwordPatch kShadowSizePatchLow{.address = 0x009D97BB, .original = 0x400, .patched = 0x1000};
    constexpr DwordPatch kShadowSizePatchHigh{.address = 0x009D97C2, .original = 0x400, .patched = 0x1000};
    constexpr ByteImmediatePatch kMaxNpcsPatchLow{.address = 0x00546D1D, .original = 0x69, .patched = 0xC8};
    constexpr DwordPatch kMaxNpcsPatchHigh{.address = 0x00546D1F, .original = 0x69, .patched = 0xC8};

    /// Two-byte/three-byte patches that remove the MSAA resolution gate.
    struct BytePatch
    {
        std::uintptr_t address;
        std::array<std::uint8_t, 3> original;
        std::array<std::uint8_t, 3> patched;
        std::size_t size;
    };

    constexpr std::array<BytePatch, 2> kMsaaPatches = {
        {
            {.address = 0x00E91422, .original = {0x72, 0x17}, .patched = {0xEB, 0x17}, .size = 2},
            {.address = 0x00E91178, .original = {0x0F, 0x92, 0xC1}, .patched = {0xB1, 0x01, 0x90}, .size = 3},
        },
    };

    /// void __cdecl FUN_00546d00(int count) writes engine singleton +0x28.
    using SetMaxNpcsFn = void(__cdecl*)(int);
    constexpr std::uintptr_t kSetMaxNpcsAddress = 0x00546D00;

    AltairFix::Game::GraphicsTweaks::Settings g_settings{};

    /// @brief Writes a DWORD through a fixed game address.
    void WriteDword(std::uintptr_t address, std::uint32_t value)
    {
        auto* target = reinterpret_cast<std::uint32_t*>(address); // NOLINT(performance-no-int-to-ptr)
        DWORD previousProtection = 0;
        if (VirtualProtect(target, sizeof(value), PAGE_READWRITE, &previousProtection) == FALSE)
        {
            return;
        }

        *target = value; // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        DWORD ignored = 0;
        VirtualProtect(target, sizeof(value), previousProtection, &ignored);
    }

    /// @brief Writes a float through a fixed game address.
    void WriteFloat(std::uintptr_t address, float value)
    {
        auto* target = reinterpret_cast<float*>(address); // NOLINT(performance-no-int-to-ptr)
        DWORD previousProtection = 0;
        if (VirtualProtect(target, sizeof(value), PAGE_READWRITE, &previousProtection) == FALSE)
        {
            return;
        }

        *target = value; // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        DWORD ignored = 0;
        VirtualProtect(target, sizeof(value), previousProtection, &ignored);
    }

    /// @brief Applies or restores one immediate patch with a signature check.
    void ApplyImmediate(const DwordPatch& patch, bool raised)
    {
        auto* target = reinterpret_cast<std::uint32_t*>(patch.address); // NOLINT(performance-no-int-to-ptr)
        const std::uint32_t current = *target;                          // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        if (current != patch.original && current != patch.patched)
        {
            spdlog::warn("[graphics] immediate patch skipped reason=signature-mismatch address=0x{:X}", patch.address);
            return;
        }

        WriteDword(patch.address, raised ? patch.patched : patch.original);
    }

    /// @brief Applies or restores one 8-bit immediate patch.
    void ApplyByteImmediate(const ByteImmediatePatch& patch, bool raised)
    {
        auto* target = reinterpret_cast<std::uint8_t*>(patch.address); // NOLINT(performance-no-int-to-ptr)
        const std::uint8_t current = *target;                          // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        if (current != patch.original && current != patch.patched)
        {
            spdlog::warn("[graphics] immediate patch skipped reason=signature-mismatch address=0x{:X}", patch.address);
            return;
        }

        DWORD previousProtection = 0;
        if (VirtualProtect(target, 1, PAGE_READWRITE, &previousProtection) == FALSE)
        {
            return;
        }

        *target = raised ? patch.patched : patch.original; // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)
        DWORD ignored = 0;
        VirtualProtect(target, 1, previousProtection, &ignored);
    }

    /// @brief Applies or restores the MSAA gate patches.
    void ApplyMsaaPatches(bool enable)
    {
        for (const BytePatch& patch : kMsaaPatches)
        {
            auto* target = reinterpret_cast<std::uint8_t*>(patch.address); // NOLINT(performance-no-int-to-ptr)
            std::array<std::uint8_t, 3> current{};
            std::memcpy(current.data(), target, patch.size); // NOLINT(clang-analyzer-optin.core.FixedAddressDereference)

            const auto* original = patch.original.data();
            const auto* patched = patch.patched.data();
            const bool isOriginal = std::equal(original, original + patch.size, current.begin());
            const bool isPatched = std::equal(patched, patched + patch.size, current.begin());
            if (!isOriginal && !isPatched)
            {
                spdlog::warn("[graphics] MSAA patch skipped reason=signature-mismatch address=0x{:X}", patch.address);
                continue;
            }

            const auto* desired = enable ? patched : original;
            DWORD previousProtection = 0;
            if (VirtualProtect(target, patch.size, PAGE_READWRITE, &previousProtection) == FALSE)
            {
                continue;
            }

            std::memcpy(target, desired, patch.size);
            DWORD ignored = 0;
            VirtualProtect(target, patch.size, previousProtection, &ignored);
        }
    }

    /// @brief Writes the live and mirrored option fields.
    void WriteFields()
    {
        WriteDword(kOptions + kShadowDistanceUi, static_cast<std::uint32_t>(g_settings.shadowDistance));
        WriteDword(kOptions + kShadowDistanceEngine, static_cast<std::uint32_t>(g_settings.shadowDistance));
        WriteDword(kOptions + kShadowSizeUi, static_cast<std::uint32_t>(g_settings.shadowSize));
        WriteDword(kOptions + kShadowSizeEngine, static_cast<std::uint32_t>(g_settings.shadowSize));
        WriteDword(kOptions + kDistanceLodUi, static_cast<std::uint32_t>(g_settings.distanceLod));
        WriteDword(kOptions + kDistanceLodEngine, static_cast<std::uint32_t>(g_settings.distanceLod));
        WriteFloat(kOptions + kCullSmallUi, g_settings.cullSmall);
        WriteFloat(kOptions + kCullSmallEngine, g_settings.cullSmall);
        WriteFloat(kOptions + kCullMediumUi, g_settings.cullMedium);
        WriteFloat(kOptions + kCullMediumEngine, g_settings.cullMedium);
    }

    /// @brief Calls the game's NPC-count setter with the configured value.
    void WriteNpcCount()
    {
        // The engine singleton is allocated during startup; the setter
        // dereferences it, so skip until it exists.
        const void* const engine = *reinterpret_cast<void**>(0x01A11980); // NOLINT(performance-no-int-to-ptr,clang-analyzer-optin.core.FixedAddressDereference)
        if (engine == nullptr)
        {
            return;
        }

        const auto setter = reinterpret_cast<SetMaxNpcsFn>(kSetMaxNpcsAddress); // NOLINT(performance-no-int-to-ptr)
        setter(g_settings.maxNpcs);
    }
} // namespace

namespace AltairFix::Game::GraphicsTweaks
{
    void Apply(const Settings& settings)
    {
        g_settings = settings;

        const bool lodRaised = settings.distanceLod > 5;
        ApplyByteImmediate(kDistanceLodPatchLow, lodRaised);
        ApplyImmediate(kDistanceLodPatchHigh, lodRaised);

        const bool shadowSizeRaised = settings.shadowSize > 1024;
        ApplyImmediate(kShadowSizePatchLow, shadowSizeRaised);
        ApplyImmediate(kShadowSizePatchHigh, shadowSizeRaised);

        const bool npcsRaised = settings.maxNpcs > 105;
        ApplyByteImmediate(kMaxNpcsPatchLow, npcsRaised);
        ApplyImmediate(kMaxNpcsPatchHigh, npcsRaised);

        ApplyMsaaPatches(settings.msaaAllResolutions);

        WriteFields();
        WriteNpcCount();
    }

    Settings Current()
    {
        return g_settings;
    }

    void Refresh()
    {
        WriteFields();
        WriteNpcCount();
    }

    void LogStatus()
    {
        spdlog::info("[graphics] distance_lod={} max_npcs={} shadow_distance={} cull={:.2f}/{:.2f} shadow_size={} msaa={}",
                     g_settings.distanceLod,
                     g_settings.maxNpcs,
                     g_settings.shadowDistance,
                     g_settings.cullSmall,
                     g_settings.cullMedium,
                     g_settings.shadowSize,
                     g_settings.msaaAllResolutions);
    }
} // namespace AltairFix::Game::GraphicsTweaks
