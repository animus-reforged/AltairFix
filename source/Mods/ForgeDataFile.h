#ifndef ALTAIRFIX_MODS_FORGEDATAFILE_H
#define ALTAIRFIX_MODS_FORGEDATAFILE_H

#include "Mods/ForgeArchive.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AltairFix::Game::ForgeDataFile
{
    /// @brief One resource inside an unpacked `.data` container.
    struct ResourcePatch
    {
        /// @brief Zero-based resource index from the unpacked file name.
        std::uint32_t index = 0;

        /// @brief File containing the complete replacement resource record.
        std::filesystem::path path;
    };

    /// @brief Rebuilds one `.data` container with resource records replaced.
    ///
    /// The original container is read from @p baseArchive. The resulting
    /// container keeps the original resource table and writes the modified
    /// resource blocks uncompressed, which the game accepts without needing an
    /// LZO compressor.
    ///
    /// @param baseArchive Game forge archive that owns @p baseEntry.
    /// @param baseEntry Top-level `.data` entry to patch.
    /// @param patches Resource replacements.
    /// @param output Receives the rebuilt `.data` bytes.
    /// @param error Receives a diagnostic when the container cannot be rebuilt.
    /// @return @c true on success.
    [[nodiscard]] bool BuildPatched(const std::filesystem::path& baseArchive, const ForgeArchive::Entry& baseEntry, const std::vector<ResourcePatch>& patches,
                                    std::vector<std::uint8_t>& output, std::string& error);

    /// @brief Rebuilds a `.data` container from bytes already in memory.
    [[nodiscard]] bool BuildPatchedFromBytes(const std::uint8_t* original, std::size_t originalSize, const std::vector<ResourcePatch>& patches,
                                             std::vector<std::uint8_t>& output, std::string& error);
} // namespace AltairFix::Game::ForgeDataFile

#endif // ALTAIRFIX_MODS_FORGEDATAFILE_H
