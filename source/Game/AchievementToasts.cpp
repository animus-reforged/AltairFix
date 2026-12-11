#include "Game/AchievementToasts.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <new>
#include <safetyhook.hpp>
#include <string>
#include <utility>
#include <vector>

namespace
{
    /// Preferred image base of the executable (fixed; no ASLR).
    constexpr std::uintptr_t kImageBase = 0x00400000;

    /// XenonAccomplishmentOutput vfunc slot 9 on PC: an empty `ret 4` stub
    /// called as thiscall(output, accomplishment) when one completes.
    constexpr std::uintptr_t kXenonStubAddress = 0x005C1340;
    constexpr std::array<std::uint8_t, 3> kXenonStubSignature = {0xC2, 0x04, 0x00};

    /// XenonAccomplishmentOutput vftable slot 9 (must point at the stub).
    constexpr std::uintptr_t kXenonVtableSlot9Address = 0x01691BA0;

    /// AccomplishmentManager singleton pointer.
    constexpr std::uintptr_t kAccManagerAddress = 0x01A11A68;

    /// Number of achievement slots in the manager configuration array.
    constexpr std::size_t kAchievementCount = 44;

    /// Defender of the People patch site and helpers.
    /// Free-mission completion currently posts event 0xF4 with value 0, so
    /// the per-city monitors counting distinct values never complete.
    constexpr std::uintptr_t kFmPatchAddress = 0x00C408D9;
    constexpr std::uintptr_t kPostGameEventAddress = 0x00D5EF90;
    constexpr std::uintptr_t kPostRegionEventAddress = 0x00D5F080;
    constexpr std::uintptr_t kHandleManagerAddress = 0x01A1E218;
    constexpr std::uintptr_t kObjectToHandleAddress = 0x0090E500;
    constexpr std::uintptr_t kCurrentWorldAddress = 0x00419880;
    constexpr std::size_t kFmPatchSize = 54;
    constexpr int kDefenderPostCap = 600;

    /// Runtime toggles.
    std::atomic_bool g_toastsEnabled{false};
    std::atomic_bool g_defenderEnabled{false};

    /// Pending toast texts (game thread produces, overlay thread drains).
    std::mutex g_queueMutex;
    std::deque<std::string> g_queue;

    /// Tick deadline until which the overlay must keep rendering toasts.
    std::atomic<std::int64_t> g_toastActiveUntilMs{0};

    /// Installed unlock hook (never removed once created).
    safetyhook::InlineHook* g_unlockHook = nullptr;

    /// Defender patch state.
    bool g_defenderPatched = false;
    std::array<std::uint8_t, kFmPatchSize> g_defenderOriginal{};
    int g_defenderPostTotal = 0;
    std::uint64_t g_passTick = 0;

    /// Tracker reads are only safe after Install verified the layout.
    std::atomic_bool g_trackerAvailable{false};

    using UnlockFunction = void(__fastcall*)(void* output, void* edx, void* accomplishment);
    using PostRegionFunction = void(__cdecl*)(int eventId, int handle);
    using CurrentWorldFunction = std::uint32_t(__cdecl*)();
    using MonitorTypeHashFunction = std::uint32_t(__attribute__((thiscall)) *)(void* monitor);

    /// @brief Resolves a preferred-base address in the running module.
    [[nodiscard]] std::uint8_t* ModuleBytes(std::uintptr_t address)
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (module == nullptr)
        {
            return nullptr;
        }

        return reinterpret_cast<std::uint8_t*>(module) + (address - kImageBase); // NOLINT(performance-no-int-to-ptr)
    }

    /// @brief Verifies bytes in the running module (signature guard).
    template <std::size_t N> [[nodiscard]] bool HasSignature(std::uintptr_t address, const std::array<std::uint8_t, N>& signature)
    {
        const std::uint8_t* bytes = ModuleBytes(address);
        if (bytes == nullptr)
        {
            return false;
        }

        return std::equal(signature.begin(), signature.end(), bytes);
    }

    /// @brief Reads one u32 in this process; zero on failure.
    [[nodiscard]] std::uint32_t ReadU32(std::uintptr_t address)
    {
        std::uint32_t value = 0;
        SIZE_T read = 0;
        const void* const source = reinterpret_cast<const void*>(address); // NOLINT(performance-no-int-to-ptr)
        if (ReadProcessMemory(GetCurrentProcess(), source, &value, sizeof(value), &read) == FALSE || read != sizeof(value))
        {
            return 0;
        }

        return value;
    }

    /// @brief Reads bytes in this process; false on failure.
    [[nodiscard]] bool ReadBytes(std::uintptr_t address, void* destination, std::size_t size)
    {
        SIZE_T read = 0;
        const void* const source = reinterpret_cast<const void*>(address); // NOLINT(performance-no-int-to-ptr)
        return ReadProcessMemory(GetCurrentProcess(), source, destination, size, &read) != FALSE && read == size;
    }

    /// @brief Resolves an accomplishment object to its 0..43 slot, or -1.
    ///
    /// Walks AccomplishmentManager -> +8 config list -> +4 second config ->
    /// +8 array of accomplishment pointers. Objects not in the array
    /// (playtest/tutorial tracking accomplishments) return -1 and are ignored.
    [[nodiscard]] int ResolveSlot(std::uintptr_t accomplishment)
    {
        const std::uint32_t manager = ReadU32(kAccManagerAddress);
        if (manager == 0)
        {
            return -1;
        }

        const std::uint32_t configs = ReadU32(manager + 8U);
        const std::uint32_t config = configs != 0 ? ReadU32(configs + 4U) : 0;
        const std::uint32_t array = config != 0 ? ReadU32(config + 8U) : 0;
        if (array == 0)
        {
            return -1;
        }

        for (std::size_t slot = 0; slot < kAchievementCount; ++slot)
        {
            const std::uint32_t holder = ReadU32(array + (slot * sizeof(std::uint32_t)));
            if (holder != 0 && ReadU32(holder) == accomplishment)
            {
                return static_cast<int>(slot);
            }
        }

        return -1;
    }

    /// @brief Copies the accomplishment's in-game name string (acc+0x10).
    ///
    /// The string is serialized in DataPC.forge and loaded by the game, so
    /// the toast text always comes from the shipped game data.
    [[nodiscard]] std::string CopyAccomplishmentText(std::uintptr_t accomplishment)
    {
        const std::uint32_t textAddress = ReadU32(accomplishment + 0x10U);
        if (textAddress == 0)
        {
            return {};
        }

        std::array<char, 256> buffer{};
        if (!ReadBytes(textAddress, buffer.data(), buffer.size()))
        {
            return {};
        }

        std::size_t length = 0;
        while (length < buffer.size() && buffer[length] != '\0')
        {
            ++length;
        }

        if (length == 0 || length > 200)
        {
            return {};
        }

        return {buffer.data(), length};
    }

    /// @brief Returns a monitor's type hash via its vfunc slot 5 getter.
    ///
    /// The getter returns CRC32 of the monitor class name. Zero when the
    /// object or vtable does not look like a game monitor.
    [[nodiscard]] std::uint32_t GetMonitorTypeHash(std::uintptr_t monitor)
    {
        const std::uint32_t vtable = ReadU32(monitor);
        if (vtable == 0)
        {
            return 0;
        }

        const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        if (module == 0 || vtable < module || vtable >= module + 0x2000000U)
        {
            return 0;
        }

        const std::uint32_t functionAddress = ReadU32(vtable + 0x14U); // slot 5
        if (functionAddress < static_cast<std::uint32_t>(module) || functionAddress >= static_cast<std::uint32_t>(module + 0x2000000U))
        {
            return 0;
        }

        const auto getter = reinterpret_cast<MonitorTypeHashFunction>(functionAddress); // NOLINT(performance-no-int-to-ptr)
        return getter(reinterpret_cast<void*>(monitor));                                // NOLINT(performance-no-int-to-ptr)
    }

    /// @brief Fills numeric progress for monitor types that expose counters.
    ///
    /// Field offsets come from each monitor's dump/load functions. Binary
    /// monitors (mission/event) leave hasProgress false and show state only.
    void ReadProgress(std::uintptr_t monitor, AltairFix::Game::AchievementToasts::TrackerRow& row)
    {
        constexpr std::uint32_t kLimitedCounter = 0x85D7C27CU;
        constexpr std::uint32_t kLimitedAdditionalDataCounter = 0xD32EF06CU;
        constexpr std::uint32_t kUniqueEventMonitor = 0x8384BF50U;
        constexpr std::uint32_t kAfsCounterMonitor = 0xB8CFF202U;
        constexpr std::uint32_t kBracketCounterMonitor = 0xE3511E9EU;
        constexpr std::uint32_t kBracketTimeLapseMonitor = 0x71FC0B5DU;
        constexpr std::uint32_t kAndMonitor = 0xF75BD632U;

        std::uint32_t current = 0;
        std::uint32_t target = 0;
        bool isTime = false;
        switch (GetMonitorTypeHash(monitor))
        {
        case kLimitedCounter:
            current = ReadU32(monitor + 0x10U);
            target = ReadU32(monitor + 0x14U);
            break;
        case kLimitedAdditionalDataCounter:
            current = ReadU32(monitor + 0x14U);
            target = ReadU32(monitor + 0x18U);
            break;
        case kUniqueEventMonitor:
        case kAfsCounterMonitor:
            current = ReadU32(monitor + 0x20U) & 0x3FFFU;
            target = ReadU32(monitor + 0x14U);
            break;
        case kBracketCounterMonitor:
            current = ReadU32(monitor + 0x1CU);
            target = ReadU32(monitor + 0x20U);
            break;
        case kBracketTimeLapseMonitor:
            current = ReadU32(monitor + 0x18U);
            target = ReadU32(monitor + 0x20U);
            isTime = true;
            break;
        case kAndMonitor:
        {
            const std::uint32_t subCount = ReadU32(monitor + 0xCU) & 0x3FFFU;
            const std::uint32_t subs = ReadU32(monitor + 8U);
            if (subs == 0 || subCount == 0 || subCount > 256)
            {
                return;
            }

            target = subCount;
            for (std::uint32_t index = 0; index < subCount; ++index)
            {
                const std::uint32_t sub = ReadU32(subs + (index * sizeof(std::uint32_t)));
                if (sub != 0 && (ReadU32(sub + 4U) & 0xFFU) != 0)
                {
                    ++current;
                }
            }

            break;
        }
        default:
            return;
        }

        if (target == 0 || target >= 1000000000U)
        {
            return;
        }

        row.hasProgress = true;
        row.isTime = isTime;
        row.current = current;
        row.target = target;
    }

    /// @brief Unlock notification detour replacing the Xenon slot-9 stub.
    // NOLINTNEXTLINE(misc-const-correctness) - signature must match the game call.
    void __fastcall OnUnlock(void* /*output*/, void* /*edx*/, void* accomplishment)
    {
        if (!g_toastsEnabled.load(std::memory_order_relaxed) || accomplishment == nullptr)
        {
            return;
        }

        const auto object = reinterpret_cast<std::uintptr_t>(accomplishment);
        const int slot = ResolveSlot(object);
        if (slot < 0)
        {
            return;
        }

        std::string text = CopyAccomplishmentText(object);
        if (text.empty())
        {
            return;
        }

        {
            const std::scoped_lock lock(g_queueMutex);
            if (g_queue.size() >= 16)
            {
                g_queue.pop_front();
            }

            g_queue.push_back(text);
        }

        // Keep the overlay rendering until the toast has been displayed.
        g_toastActiveUntilMs.store(static_cast<std::int64_t>(GetTickCount64()) + 6000, std::memory_order_release);

        spdlog::info("[achievements] unlocked slot={} text={}", slot, text);
    }

    /// @brief Builds the original 54-byte free-mission event sequence.
    ///
    /// Adapted from AC1Ach by TpRedNinja (MIT).
    void AppendU32(std::array<std::uint8_t, kFmPatchSize>& bytes, std::size_t& offset, std::uint32_t value)
    {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
        offset += sizeof(value);
    }

    [[nodiscard]] std::array<std::uint8_t, kFmPatchSize> BuildDefenderOriginal()
    {
        std::array<std::uint8_t, kFmPatchSize> bytes{};
        std::size_t offset = 0;
        const auto put = [&bytes, &offset](std::initializer_list<std::uint8_t> chunk)
        {
            for (const std::uint8_t byte : chunk)
            {
                bytes[offset++] = byte;
            }
        };

        put({0x6A, 0x00, 0x68, 0xF4, 0, 0, 0, 0xC6, 0x86, 0x41, 1, 0, 0, 1}); // push 0 / push 0F4h / mov byte [esi+141h], 1
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kPostGameEventAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call PostGameEvent
        put({0x83, 0xC4, 4, 0x89, 0x64, 0x24, 0x18, 0x8B, 0xFC, 0x56, 0xB9});
        AppendU32(bytes, offset, static_cast<std::uint32_t>(kHandleManagerAddress)); // mov ecx, HandleManager
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kObjectToHandleAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call object -> handle
        put({0x68, 5, 1, 0, 0, 0x89, 7});                                                                // push 105h / mov [edi], eax
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kPostRegionEventAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call PostCollectableRegionEvent
        put({0x83, 0xC4, 8});                                                                            // add esp, 8
        return bytes;
    }

    /// @brief Builds the replacement sequence posting 0xF4 as a region event.
    ///
    /// Adapted from AC1Ach by TpRedNinja (MIT).
    [[nodiscard]] std::array<std::uint8_t, kFmPatchSize> BuildDefenderReplacement()
    {
        std::array<std::uint8_t, kFmPatchSize> bytes{};
        bytes.fill(0x90); // NOP padding
        std::size_t offset = 0;
        const auto put = [&bytes, &offset](std::initializer_list<std::uint8_t> chunk)
        {
            for (const std::uint8_t byte : chunk)
            {
                bytes[offset++] = byte;
            }
        };

        put({0x6A, 0x00});                   // push 0 (handle slot)
        put({0xC6, 0x86, 0x41, 1, 0, 0, 1}); // mov byte [esi+141h], 1
        put({0x56});                         // push esi
        put({0xB9});
        AppendU32(bytes, offset, static_cast<std::uint32_t>(kHandleManagerAddress)); // mov ecx, HandleManager
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kObjectToHandleAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call object -> handle
        put({0x89, 0x04, 0x24});                                                                         // mov [esp], eax
        put({0x68});
        AppendU32(bytes, offset, 0xF4); // push 0F4h
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kPostRegionEventAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call PostCollectableRegionEvent(0xF4, handle)
        put({0x83, 0xC4, 4});                                                                            // add esp, 4
        put({0x68});
        AppendU32(bytes, offset, 0x105); // push 105h
        put({0xE8});
        AppendU32(bytes,
                  offset,
                  static_cast<std::uint32_t>(static_cast<std::int64_t>(kPostRegionEventAddress) -
                                             static_cast<std::int64_t>(kFmPatchAddress + offset + 4U))); // call PostCollectableRegionEvent(261, handle)
        put({0x83, 0xC4, 8});                                                                            // add esp, 8
        return bytes;
    }

    /// @brief Writes the Defender patch after exact byte verification.
    bool ApplyDefenderPatch()
    {
        std::uint8_t* target = ModuleBytes(kFmPatchAddress);
        if (target == nullptr)
        {
            return false;
        }

        const auto original = BuildDefenderOriginal();
        const auto replacement = BuildDefenderReplacement();
        std::array<std::uint8_t, kFmPatchSize> current{};
        if (!ReadBytes(kFmPatchAddress, current.data(), current.size()))
        {
            return false;
        }

        if (current == replacement)
        {
            g_defenderOriginal = original;
            g_defenderPatched = true;
            return true;
        }

        if (current != original)
        {
            spdlog::warn("[achievements] defender patch skipped reason=byte-mismatch address=0x{:X}", kFmPatchAddress);
            return false;
        }

        DWORD previousProtection = 0;
        if (VirtualProtect(target, kFmPatchSize, PAGE_EXECUTE_READWRITE, &previousProtection) == FALSE)
        {
            return false;
        }

        std::memcpy(target, replacement.data(), replacement.size());
        DWORD ignored = 0;
        VirtualProtect(target, kFmPatchSize, previousProtection, &ignored);
        FlushInstructionCache(GetCurrentProcess(), target, kFmPatchSize);
        g_defenderOriginal = original;
        g_defenderPatched = true;
        spdlog::info("[achievements] defender patch applied address=0x{:X} t=+{}ms", kFmPatchAddress, AltairFix::Logging::ElapsedMilliseconds());
        return true;
    }

    /// @brief Validated Defender monitor data for one city slot.
    struct DefenderSlotState
    {
        std::uint32_t monitor = 0;
        std::uint32_t list = 0;
        std::uint32_t used = 0;
        std::uint32_t usedHeader = 0;
        std::uint32_t rescueCount = 0;
        std::uint32_t usedCount = 0;
    };

    /// @brief Resolves and validates one Defender slot (19..21) against the
    /// current world; false when the slot must be skipped this pass.
    [[nodiscard]] bool ResolveDefenderSlot(int slot, std::uint32_t array, std::uint32_t world, DefenderSlotState& state)
    {
        const std::uint32_t entry = ReadU32(array + (static_cast<std::size_t>(slot) * sizeof(std::uint32_t)));
        const std::uint32_t accomplishment = entry != 0 ? ReadU32(entry) : 0;
        if (accomplishment == 0)
        {
            return false;
        }

        const std::uint32_t monitor = ReadU32(accomplishment + 0x14U);
        if (monitor == 0 || ReadU32(monitor + 8U) != 0xF4U || (ReadU32(monitor + 4U) & 0xFFU) != 0)
        {
            return false; // wrong monitor, or already complete
        }

        const std::uint32_t table = ReadU32(monitor + 0x18U);
        if (table == 0)
        {
            return false;
        }

        const std::uint32_t entries = ReadU32(table + 0xCU);
        const std::uint32_t entryCount = ReadU32(table + 0x10U) & 0x3FFFU;
        if (entries == 0 || entryCount != 1)
        {
            return false;
        }

        const std::uint32_t worldRef = ReadU32(entries);
        const std::uint32_t list = ReadU32(entries + 4U);
        const std::uint32_t rescueCount = ReadU32(entries + 8U) & 0x3FFFU;
        const std::uint32_t worldHandle = (ReadU32(worldRef + 8U) & 0x10000000U) != 0 ? ReadU32(worldRef) : 0;
        if (worldHandle != world || list == 0 || rescueCount == 0 || rescueCount > 255)
        {
            return false; // player is not in this city
        }

        const std::uint32_t used = ReadU32(monitor + 0x1CU);
        const std::uint32_t usedHeader = ReadU32(monitor + 0x20U);
        const std::uint32_t usedCount = usedHeader & 0x3FFFU;
        if (used == 0 || usedCount > 255)
        {
            return false;
        }

        state = DefenderSlotState{.monitor = monitor, .list = list, .used = used, .usedHeader = usedHeader, .rescueCount = rescueCount, .usedCount = usedCount};
        return true;
    }

    /// @brief Rewrites the used-rescue list without stale entries (rescues
    /// completed before the patch); false when the list was unreadable.
    bool PruneStaleDefenderEntries(int slot, DefenderSlotState& state)
    {
        std::array<std::uint8_t, 256> keep{};
        std::size_t keepCount = 0;
        int removed = 0;
        bool readable = true;
        for (std::uint32_t index = 0; index < state.usedCount; ++index)
        {
            std::uint8_t usedIndex = 0;
            if (!ReadBytes(state.used + index, &usedIndex, sizeof(usedIndex)))
            {
                readable = false;
                break;
            }

            const std::uint32_t handle = usedIndex < state.rescueCount ? ReadU32(state.list + (usedIndex * sizeof(std::uint32_t))) : 0;
            const std::uint32_t item = handle != 0 ? ReadU32(handle) : 0;
            if (item != 0 && ReadU32(item + 0x44U) == 3U)
            {
                keep[keepCount++] = usedIndex;
            }
            else
            {
                ++removed;
            }
        }

        if (!readable)
        {
            return false;
        }

        if (removed > 0)
        {
            SIZE_T written = 0;
            void* const usedDestination = reinterpret_cast<void*>(state.used); // NOLINT(performance-no-int-to-ptr)
            WriteProcessMemory(GetCurrentProcess(), usedDestination, keep.data(), keepCount, &written);
            const std::uint32_t newHeader = (state.usedHeader & ~0x3FFFU) | static_cast<std::uint32_t>(keepCount);
            void* const headerDestination = reinterpret_cast<void*>(state.monitor + 0x20U); // NOLINT(performance-no-int-to-ptr)
            WriteProcessMemory(GetCurrentProcess(), headerDestination, &newHeader, sizeof(newHeader), &written);
            spdlog::info("[achievements] defender slot={} removed_stale={}", slot, removed);
            state.usedCount = static_cast<std::uint32_t>(keepCount);
        }

        return true;
    }

    /// @brief Posts region event 0xF4 for completed rescues missing from the
    /// monitor's used list.
    void PostMissingDefenderRescues(int slot, const DefenderSlotState& state, PostRegionFunction postRegion)
    {
        int posted = 0;
        for (std::uint32_t index = 0; index < state.rescueCount && posted < 40; ++index)
        {
            const std::uint32_t handle = ReadU32(state.list + (index * sizeof(std::uint32_t)));
            if (handle == 0 || (ReadU32(handle + 8U) & 0x10000000U) == 0)
            {
                continue;
            }

            const std::uint32_t item = ReadU32(handle);
            if (item == 0 || ReadU32(item + 0x44U) != 3U)
            {
                continue; // only completed rescues
            }

            bool have = false;
            for (std::uint32_t usedIndex = 0; usedIndex < state.usedCount; ++usedIndex)
            {
                std::uint8_t existing = 0;
                if (ReadBytes(state.used + usedIndex, &existing, sizeof(existing)) && existing == static_cast<std::uint8_t>(index))
                {
                    have = true;
                    break;
                }
            }

            if (have)
            {
                continue;
            }

            postRegion(0xF4, static_cast<int>(handle));
            ++posted;
            ++g_defenderPostTotal;
        }

        if (posted > 0)
        {
            spdlog::info("[achievements] defender slot={} posted_missing={}", slot, posted);
        }
    }

    /// @brief Corrects Defender monitor lists for rescues made before the fix.
    void DefenderPass()
    {
        if (!g_defenderPatched || g_defenderPostTotal > kDefenderPostCap)
        {
            return;
        }

        const std::uint32_t manager = ReadU32(kAccManagerAddress);
        if (manager == 0)
        {
            return;
        }

        const std::uint32_t configs = ReadU32(manager + 8U);
        const std::uint32_t config = configs != 0 ? ReadU32(configs + 4U) : 0;
        const std::uint32_t array = config != 0 ? ReadU32(config + 8U) : 0;
        if (array == 0)
        {
            return;
        }

        std::uint8_t* currentWorldPointer = ModuleBytes(kCurrentWorldAddress);
        if (currentWorldPointer == nullptr)
        {
            return;
        }

        const auto currentWorld = reinterpret_cast<CurrentWorldFunction>(currentWorldPointer);
        const std::uint32_t world = currentWorld();
        if (world == 0)
        {
            return;
        }

        std::uint8_t* postRegionPointer = ModuleBytes(kPostRegionEventAddress);
        if (postRegionPointer == nullptr)
        {
            return;
        }

        const auto postRegion = reinterpret_cast<PostRegionFunction>(postRegionPointer);

        // Slots 19..21 are Defender of the People: Acre, Jerusalem, Damascus.
        for (int slot = 19; slot <= 21; ++slot)
        {
            DefenderSlotState state;
            if (!ResolveDefenderSlot(slot, array, world, state))
            {
                continue;
            }

            if (!PruneStaleDefenderEntries(slot, state))
            {
                continue;
            }

            PostMissingDefenderRescues(slot, state, postRegion);
        }
    }
} // namespace

namespace AltairFix::Game::AchievementToasts
{
    void SetEnabled(bool enabled)
    {
        g_toastsEnabled.store(enabled, std::memory_order_release);
    }

    bool IsEnabled()
    {
        return g_toastsEnabled.load(std::memory_order_relaxed);
    }

    void SetDefenderEnabled(bool enabled)
    {
        g_defenderEnabled.store(enabled, std::memory_order_release);
    }

    bool IsDefenderEnabled()
    {
        return g_defenderEnabled.load(std::memory_order_relaxed);
    }

    void Install(Renderer renderer)
    {
        if (renderer != Renderer::Direct3D9)
        {
            spdlog::info("[achievements] install skipped renderer={} reason=unsupported-renderer", GetRendererName(renderer));
            return;
        }

        if (g_defenderEnabled.load(std::memory_order_relaxed))
        {
            ApplyDefenderPatch();
        }

        if (g_unlockHook != nullptr)
        {
            return;
        }

        std::uint8_t* target = ModuleBytes(kXenonStubAddress);
        if (target == nullptr || !HasSignature(kXenonStubAddress, kXenonStubSignature))
        {
            spdlog::warn("[achievements] unlock hook skipped reason=signature-mismatch address=0x{:X}", kXenonStubAddress);
            return;
        }

        if (ReadU32(kXenonVtableSlot9Address) != static_cast<std::uint32_t>(kXenonStubAddress))
        {
            spdlog::warn("[achievements] unlock hook skipped reason=vtable-mismatch slot=0x{:X}", kXenonVtableSlot9Address);
            return;
        }

        g_trackerAvailable.store(true, std::memory_order_release);

        // Create disabled so the detour cannot run before g_unlockHook is set.
        auto created = safetyhook::InlineHook::create(target,
                                                      reinterpret_cast<void*>(&OnUnlock),
                                                      safetyhook::InlineHook::StartDisabled); // NOLINT(performance-no-int-to-ptr)
        if (!created)
        {
            spdlog::warn("[achievements] unlock hook install failed target=0x{:X} safetyhook_error={}",
                         kXenonStubAddress,
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::InlineHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[achievements] unlock hook install failed target=0x{:X} reason=out-of-memory", kXenonStubAddress);
            return;
        }

        g_unlockHook = hook;
        const auto enabled = g_unlockHook->enable();
        if (!enabled)
        {
            spdlog::warn("[achievements] unlock hook enable failed target=0x{:X} safetyhook_error={}",
                         kXenonStubAddress,
                         static_cast<int>(enabled.error().type));
            delete g_unlockHook;
            g_unlockHook = nullptr;
            return;
        }

        spdlog::info("[achievements] unlock hook installed target=0x{:X} t=+{}ms", kXenonStubAddress, Logging::ElapsedMilliseconds());
    }

    void TakePendingToasts(std::vector<std::string>& out)
    {
        const std::scoped_lock lock(g_queueMutex);
        out.insert(out.end(), g_queue.begin(), g_queue.end());
        g_queue.clear();
    }

    bool HasActiveToasts()
    {
        {
            const std::scoped_lock lock(g_queueMutex);
            if (!g_queue.empty())
            {
                return true;
            }
        }

        return GetTickCount64() < static_cast<std::uint64_t>(g_toastActiveUntilMs.load(std::memory_order_acquire));
    }

    void GetTrackerRows(std::vector<TrackerRow>& out)
    {
        out.clear();
        if (!g_trackerAvailable.load(std::memory_order_relaxed))
        {
            return;
        }

        const std::uint32_t manager = ReadU32(kAccManagerAddress);
        if (manager == 0)
        {
            return;
        }

        const std::uint32_t configs = ReadU32(manager + 8U);
        const std::uint32_t config = configs != 0 ? ReadU32(configs + 4U) : 0;
        const std::uint32_t array = config != 0 ? ReadU32(config + 8U) : 0;
        if (array == 0)
        {
            return;
        }

        out.reserve(kAchievementCount);
        for (std::size_t slot = 0; slot < kAchievementCount; ++slot)
        {
            const std::uint32_t holder = ReadU32(array + (slot * sizeof(std::uint32_t)));
            const std::uint32_t accomplishment = holder != 0 ? ReadU32(holder) : 0;
            if (accomplishment == 0)
            {
                continue;
            }

            TrackerRow row;
            row.slot = static_cast<int>(slot);
            row.text = CopyAccomplishmentText(accomplishment);
            row.state = static_cast<int>(ReadU32(accomplishment + 8U));
            const std::uint32_t monitor = ReadU32(accomplishment + 0x14U);
            if (monitor != 0)
            {
                ReadProgress(monitor, row);
            }

            out.push_back(std::move(row));
        }
    }

    void DefenderPassTick()
    {
        if (!g_defenderEnabled.load(std::memory_order_relaxed) || !g_defenderPatched)
        {
            return;
        }

        if (++g_passTick % 180U == 0U)
        {
            DefenderPass();
        }
    }

    void LogStatus()
    {
        spdlog::info("[achievements] toasts={} defender={} defender_patched={}", IsEnabled(), IsDefenderEnabled(), g_defenderPatched);
    }
} // namespace AltairFix::Game::AchievementToasts
