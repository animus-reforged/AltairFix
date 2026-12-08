#include "Mods/ForgePacker.h"

#include "Mods/ForgeDataFile.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

namespace AltairFix::Game::ForgePacker
{
    namespace
    {
        constexpr std::uint64_t FORGE_ALIGNMENT = 2048;

        class UniqueHandle
        {
        public:
            explicit UniqueHandle(HANDLE handle) noexcept : m_handle(handle) {}

            ~UniqueHandle()
            {
                if (m_handle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(m_handle);
                }
            }

            UniqueHandle(const UniqueHandle&) = delete;
            UniqueHandle& operator=(const UniqueHandle&) = delete;
            UniqueHandle(UniqueHandle&&) = delete;
            UniqueHandle& operator=(UniqueHandle&&) = delete;

            [[nodiscard]] HANDLE Get() const noexcept
            {
                return m_handle;
            }

            [[nodiscard]] bool IsValid() const noexcept
            {
                return m_handle != INVALID_HANDLE_VALUE;
            }

        private:
            HANDLE m_handle = INVALID_HANDLE_VALUE;
        };

        [[nodiscard]] bool ReadWholeFile(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                return false;
            }
            bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            return true;
        }

        [[nodiscard]] bool WriteAt(HANDLE handle, std::uint64_t offset, const void* data, std::size_t size)
        {
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) == FALSE)
            {
                return false;
            }

            const auto* cursor = static_cast<const std::uint8_t*>(data);
            std::size_t remaining = size;
            while (remaining > 0U)
            {
                DWORD written = 0;
                const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 0x10000000U));
                if (WriteFile(handle, cursor, chunk, &written, nullptr) == FALSE || written == 0U)
                {
                    return false;
                }
                cursor += written;
                remaining -= written;
            }
            return true;
        }

        [[nodiscard]] std::uint64_t AlignUp(std::uint64_t value, std::uint64_t alignment)
        {
            return (value + alignment - 1U) / alignment * alignment;
        }

        struct MergedPatch
        {
            std::uint32_t entryIndex = 0;
            std::uint32_t entryId = 0;
            std::filesystem::path sourceForge;
            ForgeArchive::Entry sourceEntry;
            std::filesystem::path dataFile;
            std::unordered_map<std::uint32_t, ForgeDataFile::ResourcePatch> resources;
        };
    } // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity, readability-function-size) - archive packing steps
    bool BuildPatchedForge(const std::filesystem::path& baseForge, const std::vector<Patch>& patches, const std::filesystem::path& outputForge,
                           std::string& error)
    {
        const ForgeArchive::Package package = ForgeArchive::Parse(baseForge);
        if (!package.error.empty())
        {
            error = "could not parse base forge: " + package.error;
            return false;
        }
        std::unordered_map<std::uint32_t, const ForgeArchive::Entry*> entriesById;
        std::unordered_map<std::uint32_t, const ForgeArchive::Entry*> entriesByIndex;
        for (const ForgeArchive::Entry& entry : package.entries)
        {
            entriesById[entry.id] = &entry;
            entriesByIndex[entry.index] = &entry;
        }

        std::error_code copyError;
        std::filesystem::create_directories(outputForge.parent_path(), copyError);
        std::filesystem::remove(outputForge, copyError);
        std::filesystem::copy_file(baseForge, outputForge, std::filesystem::copy_options::overwrite_existing, copyError);
        if (copyError)
        {
            error = "could not copy base forge";
            return false;
        }

        const UniqueHandle handle(
            CreateFileW(outputForge.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!handle.IsValid())
        {
            error = "could not open temporary forge";
            return false;
        }

        LARGE_INTEGER fileSize{};
        if (GetFileSizeEx(handle.Get(), &fileSize) == FALSE || fileSize.QuadPart < 0)
        {
            error = "could not determine temporary forge size";
            return false;
        }

        std::uint64_t writeOffset = AlignUp(static_cast<std::uint64_t>(fileSize.QuadPart), FORGE_ALIGNMENT);

        std::unordered_map<std::uint64_t, MergedPatch> mergedPatches;
        for (const Patch& patch : patches)
        {
            const std::uint64_t key = patch.entryId != 0U ? (0x100000000ULL | patch.entryId) : patch.entryIndex;
            MergedPatch& target = mergedPatches[key];
            target.entryIndex = patch.entryIndex;
            if (patch.entryId != 0U)
            {
                target.entryId = patch.entryId;
            }

            // A later complete entry replacement supersedes earlier resource
            // patches for that entry. Resource patches from this package still
            // apply on top of the new base.
            if (!patch.sourceForge.empty())
            {
                target.sourceForge = patch.sourceForge;
                target.sourceEntry = patch.sourceEntry;
                target.dataFile.clear();
                target.resources.clear();
            }
            else if (!patch.dataFile.empty())
            {
                target.dataFile = patch.dataFile;
                target.sourceForge.clear();
                target.sourceEntry = {};
                target.resources.clear();
            }

            for (const ForgeDataFile::ResourcePatch& resource : patch.resources)
            {
                target.resources[resource.index] = resource;
            }
        }

        for (const auto& [key, merged] : mergedPatches)
        {
            (void)key;
            const ForgeArchive::Entry* base = nullptr;
            if (merged.entryId != 0U)
            {
                const auto found = entriesById.find(merged.entryId);
                if (found != entriesById.end())
                {
                    base = found->second;
                }
            }
            else
            {
                const auto found = entriesByIndex.find(merged.entryIndex);
                if (found != entriesByIndex.end())
                {
                    base = found->second;
                }
            }
            if (base == nullptr)
            {
                error = "base forge entry not found";
                return false;
            }

            std::vector<ForgeDataFile::ResourcePatch> resources;
            resources.reserve(merged.resources.size());
            for (const auto& [resourceIndex, resource] : merged.resources)
            {
                (void)resourceIndex;
                resources.push_back(resource);
            }

            std::vector<std::uint8_t> replacementBase;
            bool haveReplacementBase = false;
            if (!merged.dataFile.empty())
            {
                if (!ReadWholeFile(merged.dataFile, replacementBase) || replacementBase.empty() ||
                    replacementBase.size() > std::numeric_limits<std::uint32_t>::max())
                {
                    error = "could not read replacement .data file";
                    return false;
                }
                haveReplacementBase = true;
            }
            else if (!merged.sourceForge.empty())
            {
                if (merged.sourceEntry.length == 0U)
                {
                    error = "empty source forge entry";
                    return false;
                }
                replacementBase.resize(merged.sourceEntry.length);
                if (!ForgeArchive::Read(merged.sourceForge, merged.sourceEntry, 0, merged.sourceEntry.length, replacementBase.data()))
                {
                    error = "could not read source forge entry";
                    return false;
                }
                haveReplacementBase = true;
            }

            if (!haveReplacementBase && resources.empty())
            {
                continue;
            }

            std::vector<std::uint8_t> replacement;
            if (haveReplacementBase)
            {
                if (resources.empty())
                {
                    replacement = std::move(replacementBase);
                }
                else if (!ForgeDataFile::BuildPatchedFromBytes(replacementBase.data(), replacementBase.size(), resources, replacement, error))
                {
                    return false;
                }
            }
            else if (!ForgeDataFile::BuildPatched(baseForge, *base, resources, replacement, error))
            {
                return false;
            }

            if (replacement.empty() || replacement.size() > std::numeric_limits<std::uint32_t>::max())
            {
                error = "replacement .data container is too large";
                return false;
            }

            const std::uint64_t dataOffset = writeOffset;
            if (!WriteAt(handle.Get(), writeOffset, replacement.data(), replacement.size()))
            {
                error = "could not write replacement .data bytes";
                return false;
            }

            std::array<std::uint8_t, 16> record{};
            const std::uint64_t relativeOffset = dataOffset - ForgeArchive::DATA_OFFSET;
            for (std::size_t byte = 0; byte < 8U; ++byte)
            {
                record[byte] = static_cast<std::uint8_t>((relativeOffset >> (byte * 8U)) & 0xFFU);
            }
            const std::uint32_t id = base->id;
            const auto length = static_cast<std::uint32_t>(replacement.size());
            for (std::size_t byte = 0; byte < 4U; ++byte)
            {
                record[8U + byte] = static_cast<std::uint8_t>((id >> (byte * 8U)) & 0xFFU);
                record[12U + byte] = static_cast<std::uint8_t>((length >> (byte * 8U)) & 0xFFU);
            }
            if (!WriteAt(handle.Get(), base->directoryRecordOffset, record.data(), record.size()))
            {
                error = "could not update forge directory record";
                return false;
            }

            if (base->infoRecordOffset != 0U)
            {
                std::array<std::uint8_t, 4> lengthBytes{};
                for (std::size_t byte = 0; byte < 4U; ++byte)
                {
                    lengthBytes[byte] = static_cast<std::uint8_t>((length >> (byte * 8U)) & 0xFFU);
                }
                (void)WriteAt(handle.Get(), base->infoRecordOffset, lengthBytes.data(), lengthBytes.size());
            }

            writeOffset = AlignUp(dataOffset + replacement.size(), FORGE_ALIGNMENT);
        }

        return true;
    }
} // namespace AltairFix::Game::ForgePacker
