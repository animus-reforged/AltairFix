#ifndef ALTAIRFIX_GAME_MODARCHIVE_H
#define ALTAIRFIX_GAME_MODARCHIVE_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AltairFix::Game::ModArchive
{
    /// @brief One replacement texture entry, stored as a reference into its package.
    ///
    /// Package payloads are not decoded until a matching game texture is found,
    /// so a several-hundred-megabyte mod does not inflate into memory at startup.
    struct Entry
    {
        std::uint64_t hash = 0;
        std::string name;
        std::filesystem::path packagePath;
        std::uint64_t dataOffset = 0;
        std::uint32_t compressedSize = 0;
        std::uint32_t uncompressedSize = 0;
        std::uint16_t method = 0;
        bool encrypted = false;
        bool xorEncoded = false;
        std::string password;
    };

    /// @brief Parsed contents of a mod package.
    struct Package
    {
        std::vector<Entry> entries;
        std::string error;
    };

    /// @brief Reads a package's manifest and entry metadata without decoding textures.
    ///
    /// @param path File to inspect.
    /// @return Entry references, or an error message describing the failure.
    [[nodiscard]] Package Parse(const std::filesystem::path& path);

    /// @brief Decodes one texture entry from its package.
    ///
    /// @param entry Entry to extract, as returned by @c Parse.
    /// @param output Receives the decoded image bytes.
    /// @return @c true when the entry was read and decoded successfully.
    [[nodiscard]] bool Extract(const Entry& entry, std::vector<std::uint8_t>& output);
} // namespace AltairFix::Game::ModArchive

#endif // ALTAIRFIX_GAME_MODARCHIVE_H
