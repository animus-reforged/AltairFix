#include "Mods/ForgeArchive.h"

#include "Paths/Paths.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

namespace AltairFix::Game::ForgeArchive
{
    namespace
    {
        constexpr std::uint32_t FORGE_VERSION = 25;
        constexpr std::uint32_t MAX_DIRECTORIES = 64;
        constexpr std::uint32_t MAX_ENTRIES = 1'000'000;
        constexpr std::size_t DIRECTORY_HEADER_SIZE = 48;
        constexpr std::size_t ENTRY_RECORD_SIZE = 16;

        struct FileHandle
        {
            HANDLE handle = INVALID_HANDLE_VALUE;
            std::uint64_t size = 0;

            ~FileHandle()
            {
                if (handle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(handle);
                }
            }

            FileHandle(const FileHandle&) = delete;
            FileHandle& operator=(const FileHandle&) = delete;
            FileHandle() = default;
        };

        [[nodiscard]] bool OpenForRead(const std::filesystem::path& path, FileHandle& file)
        {
            file.handle = CreateFileW(path.c_str(),
                                      GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
            if (file.handle == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            LARGE_INTEGER size{};
            if (GetFileSizeEx(file.handle, &size) == FALSE || size.QuadPart < 0)
            {
                return false;
            }
            file.size = static_cast<std::uint64_t>(size.QuadPart);
            return true;
        }

        [[nodiscard]] bool ReadAt(HANDLE handle, std::uint64_t offset, void* destination, std::size_t size)
        {
            if (size == 0U)
            {
                return true;
            }

            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) == FALSE)
            {
                return false;
            }

            auto* cursor = static_cast<std::uint8_t*>(destination);
            std::size_t remaining = size;
            while (remaining > 0U)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, std::numeric_limits<DWORD>::max()));
                DWORD read = 0;
                if (ReadFile(handle, cursor, chunk, &read, nullptr) == FALSE || read == 0U)
                {
                    return false;
                }
                cursor += read;
                remaining -= read;
            }
            return true;
        }

        template <std::size_t N> [[nodiscard]] std::uint32_t ReadU32(const std::array<std::uint8_t, N>& data, std::size_t offset)
        {
            return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(data[offset + 2U]) << 16U) | (static_cast<std::uint32_t>(data[offset + 3U]) << 24U);
        }

        template <std::size_t N> [[nodiscard]] std::uint64_t ReadU64(const std::array<std::uint8_t, N>& data, std::size_t offset)
        {
            return static_cast<std::uint64_t>(ReadU32(data, offset)) | (static_cast<std::uint64_t>(ReadU32(data, offset + 4U)) << 32U);
        }

        template <std::size_t N> [[nodiscard]] std::int64_t ReadI64(const std::array<std::uint8_t, N>& data, std::size_t offset)
        {
            return static_cast<std::int64_t>(ReadU64(data, offset));
        }

        [[nodiscard]] bool RangeFits(std::uint64_t offset, std::uint64_t length, std::uint64_t limit)
        {
            return offset <= limit && length <= limit - offset;
        }
    } // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - file format parsing
    Package Parse(const std::filesystem::path& path)
    {
        Package package;
        FileHandle file;
        if (!OpenForRead(path, file))
        {
            package.error = "could not open forge file";
            return package;
        }

        std::array<std::uint8_t, DIRECTORY_HEADER_SIZE> header{};
        if (!ReadAt(file.handle, 0, header.data(), header.size()))
        {
            package.error = "could not read forge header";
            return package;
        }
        if (std::memcmp(header.data(), "scimitar\0", 9) != 0)
        {
            package.error = "not a scimitar forge archive";
            return package;
        }

        const std::uint32_t version = ReadU32(header, 9U);
        if (version != FORGE_VERSION)
        {
            package.error = "unsupported forge version " + std::to_string(version);
            return package;
        }

        const std::uint64_t headerSize = ReadU64(header, 13U);
        if (headerSize < 21U || !RangeFits(headerSize, DIRECTORY_HEADER_SIZE, file.size))
        {
            package.error = "invalid forge header size";
            return package;
        }

        std::array<std::uint8_t, DIRECTORY_HEADER_SIZE> root{};
        if (!ReadAt(file.handle, headerSize, root.data(), root.size()))
        {
            package.error = "could not read forge root directory";
            return package;
        }

        const std::uint32_t directoryCount = ReadU32(root, 28U);
        const std::int64_t firstDirectory = ReadI64(root, 32U);
        if (directoryCount == 0U || directoryCount > MAX_DIRECTORIES || firstDirectory < 0)
        {
            package.error = "invalid forge directory table";
            return package;
        }

        std::unordered_set<std::uint64_t> visited;
        std::int64_t directoryOffset = firstDirectory;
        while (directoryOffset >= 0 && visited.size() < directoryCount && visited.size() < MAX_DIRECTORIES)
        {
            const auto offset = static_cast<std::uint64_t>(directoryOffset);
            if (!visited.insert(offset).second || !RangeFits(offset, DIRECTORY_HEADER_SIZE, file.size))
            {
                package.error = "corrupt forge directory chain";
                break;
            }

            std::array<std::uint8_t, DIRECTORY_HEADER_SIZE> directory{};
            if (!ReadAt(file.handle, offset, directory.data(), directory.size()))
            {
                package.error = "could not read forge directory";
                break;
            }

            const std::uint32_t entryCount = ReadU32(directory, 0U);
            const std::int64_t nextDirectory = ReadI64(directory, 16U);
            const std::uint32_t firstIndex = ReadU32(directory, 24U);
            const std::uint64_t infoOffset = ReadU64(directory, 32U);
            const std::uint64_t entriesOffset = offset + DIRECTORY_HEADER_SIZE;
            if (entryCount > MAX_ENTRIES || !RangeFits(entriesOffset, static_cast<std::uint64_t>(entryCount) * ENTRY_RECORD_SIZE, file.size))
            {
                package.error = "corrupt forge entry table";
                break;
            }

            package.entries.reserve(package.entries.size() + entryCount);
            for (std::uint32_t index = 0; index < entryCount; ++index)
            {
                std::array<std::uint8_t, ENTRY_RECORD_SIZE> record{};
                if (!ReadAt(file.handle, entriesOffset + (static_cast<std::uint64_t>(index) * ENTRY_RECORD_SIZE), record.data(), record.size()))
                {
                    package.error = "could not read forge entry";
                    break;
                }

                Entry entry;
                entry.offset = static_cast<std::uint64_t>(ReadU32(record, 0U)) | (static_cast<std::uint64_t>(ReadU32(record, 4U)) << 32U);
                entry.id = ReadU32(record, 8U);
                entry.length = ReadU32(record, 12U);
                if (index > std::numeric_limits<std::uint32_t>::max() - firstIndex)
                {
                    continue;
                }
                entry.index = firstIndex + index;
                entry.directoryRecordOffset = entriesOffset + (static_cast<std::uint64_t>(index) * ENTRY_RECORD_SIZE);
                const std::uint64_t infoRecordOffset = infoOffset + (static_cast<std::uint64_t>(index) * 188U);
                if (infoOffset != 0U && RangeFits(infoRecordOffset, 188U, file.size))
                {
                    entry.infoRecordOffset = infoRecordOffset;
                }
                if (entry.offset > file.size || DATA_OFFSET > file.size - entry.offset || !RangeFits(entry.offset + DATA_OFFSET, entry.length, file.size))
                {
                    continue;
                }
                package.entries.push_back(entry);
            }

            directoryOffset = nextDirectory;
        }

        if (package.entries.empty() && package.error.empty())
        {
            package.error = "no forge entries found";
        }
        return package;
    }

    bool Read(const std::filesystem::path& path, const Entry& entry, std::uint32_t offset, std::uint32_t size, void* destination)
    {
        if (destination == nullptr && size > 0U)
        {
            return false;
        }
        if (offset >= entry.length)
        {
            return size == 0U;
        }
        if (size > entry.length - offset)
        {
            return false;
        }

        FileHandle file;
        if (!OpenForRead(path, file))
        {
            return false;
        }
        return ReadAt(file.handle, DATA_OFFSET + entry.offset + offset, destination, size);
    }

    bool GameArchiveExists(const std::string& archiveName)
    {
        const std::filesystem::path executable = Paths::GetModulePath(GetModuleHandleW(nullptr));
        if (executable.empty())
        {
            return false;
        }

        const std::filesystem::path archive = executable.parent_path() / std::filesystem::path(archiveName);
        const DWORD attributes = GetFileAttributesW(archive.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U;
    }
} // namespace AltairFix::Game::ForgeArchive
