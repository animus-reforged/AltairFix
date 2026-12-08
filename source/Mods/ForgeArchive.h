#ifndef ALTAIRFIX_MODS_FORGEARCHIVE_H
#define ALTAIRFIX_MODS_FORGEARCHIVE_H

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AltairFix::Game::ForgeArchive
{
    /// @brief Offset from an entry's FILEDATA header to its payload.
    inline constexpr std::uint64_t DATA_OFFSET = 0x1B8;

    /// @brief One top-level data entry from a version 25 @c .forge archive.
    ///
    /// AC1 stores entry data after a fixed 0x1B8-byte archive header. @c offset
    /// is the absolute file offset of the entry's FILEDATA header; the payload
    /// begins at @c offset + @c DATA_OFFSET.
    struct Entry
    {
        std::uint32_t id = 0;

        /// Zero-based index used by AnvilToolkit extraction folder names.
        std::uint32_t index = 0;
        std::uint64_t offset = 0;
        std::uint32_t length = 0;

        /// Absolute file offsets of the on-disk directory and metadata records.
        std::uint64_t directoryRecordOffset = 0;
        std::uint64_t infoRecordOffset = 0;
    };

    /// @brief Parsed directory metadata for a forge archive.
    struct Package
    {
        std::vector<Entry> entries;
        std::string error;
    };

    /// @brief Reads the directory tables of an AC1-compatible forge archive.
    ///
    /// Texture and asset payloads are not read. Entry ranges are validated
    /// against the file size so a malformed package cannot make the game read
    /// outside the archive.
    ///
    /// @param path Forge file to inspect.
    /// @return Entries in archive order, or an error message describing why the
    ///         file is not a supported forge archive.
    [[nodiscard]] Package Parse(const std::filesystem::path& path);

    /// @brief Reads a range from one entry payload.
    ///
    /// @param path Forge file that owns @p entry.
    /// @param entry Entry returned by @c Parse.
    /// @param offset Offset inside the entry payload.
    /// @param size Number of bytes to read.
    /// @param destination Buffer that receives exactly @p size bytes.
    /// @return @c true when the full range was read.
    [[nodiscard]] bool Read(const std::filesystem::path& path, const Entry& entry, std::uint32_t offset, std::uint32_t size, void* destination);

    /// @brief Returns whether @p archiveName exists beside the game executable.
    ///
    /// Used to flag forge mods whose file name does not match a shipped archive.
    ///
    /// @param archiveName Case-sensitive archive file name, such as
    ///                    @c DataPC.forge.
    /// @return @c true when the archive exists.
    [[nodiscard]] bool GameArchiveExists(const std::string& archiveName);
} // namespace AltairFix::Game::ForgeArchive

#endif // ALTAIRFIX_MODS_FORGEARCHIVE_H
