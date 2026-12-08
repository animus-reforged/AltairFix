#ifndef ALTAIRFIX_MODS_FORGEPACKER_H
#define ALTAIRFIX_MODS_FORGEPACKER_H

#include "Mods/ForgeArchive.h"
#include "Mods/ForgeDataFile.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AltairFix::Game::ForgePacker
{
    /// @brief One top-level entry to replace while packing a temporary forge.
    struct Patch
    {
        /// @brief Zero-based top-level entry index from the unpacked folder name.
        std::uint32_t entryIndex = 0;

        /// @brief Stable top-level entry ID. Preferred over @c entryIndex when set.
        std::uint32_t entryId = 0;

        /// @brief Forge archive containing a complete replacement entry.
        std::filesystem::path sourceForge;

        /// @brief Complete entry inside @c sourceForge.
        ForgeArchive::Entry sourceEntry;

        /// @brief Complete `.data` replacement file, or empty.
        std::filesystem::path dataFile;

        /// @brief Resource-level replacements inside the `.data` container.
        std::vector<ForgeDataFile::ResourcePatch> resources;
    };

    /// @brief Copies @p baseForge and applies forge entry patches to the copy.
    ///
    /// The original archive is never modified. Complete entry replacements and
    /// resource patches are merged by entry ID, and patched containers are
    /// appended to the copy. The on-disk directory records are updated so the
    /// game can use its normal streaming and decompression paths.
    ///
    /// @param baseForge Archive to copy.
    /// @param patches Entries to replace.
    /// @param outputForge Destination archive.
    /// @param error Receives a diagnostic on failure.
    /// @return @c true on success.
    [[nodiscard]] bool BuildPatchedForge(const std::filesystem::path& baseForge, const std::vector<Patch>& patches, const std::filesystem::path& outputForge,
                                         std::string& error);
} // namespace AltairFix::Game::ForgePacker

#endif // ALTAIRFIX_MODS_FORGEPACKER_H
