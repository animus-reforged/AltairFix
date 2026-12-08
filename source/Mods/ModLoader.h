#ifndef ALTAIRFIX_GAME_MODLOADER_H
#define ALTAIRFIX_GAME_MODLOADER_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "Mods/ForgeArchive.h"
#include "Mods/ForgeDataFile.h"
#include "Mods/ForgePacker.h"
#include "Mods/ModArchive.h"

#include <d3d9.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace AltairFix::Game::ModLoader
{
    /// @brief How a discovered package replaces game content.
    enum class ModKind : std::uint8_t
    {
        Texture,
        Forge,
        Unpacked,
    };

    /// @brief One top-level `.data` entry in an unpacked archive folder.
    struct UnpackedEntry
    {
        std::uint32_t index = 0;
        std::filesystem::path containerPath;
        std::vector<ForgeDataFile::ResourcePatch> resources;
    };

    /// @brief One discovered mod package.
    struct ModInfo
    {
        std::string name;
        std::string path;
        std::filesystem::path sourcePath;
        bool enabled = false;
        ModKind kind = ModKind::Texture;
        std::size_t textureCount = 0;
        std::size_t forgeEntryCount = 0;
        std::string targetArchive;
        std::string error;
        std::vector<ModArchive::Entry> entries;
        std::vector<ForgeArchive::Entry> forgeEntries;
        std::vector<UnpackedEntry> unpackedEntries;
    };

    /// @brief Patches and revision for one archive.
    ///
    /// Returned as one snapshot so the temporary-forge cache cannot tag old
    /// patches with a newer revision.
    struct ForgePatchSnapshot
    {
        std::vector<ForgePacker::Patch> patches;
        std::uint64_t revision = 0;
    };

    /// @brief Normalizes a game or mod forge path to a lower-case file name.
    [[nodiscard]] std::string ForgeArchiveName(std::string_view archivePath);

    /// @brief Parses enabled forge packages and installs the early file redirect.
    ///
    /// Called from DllMain after configuration and logging are ready, before
    /// the game opens its first archive. This includes unpacked resource
    /// directories because their patch maps must be ready for that first open.
    void InitializeForgeRedirects();

    /// @brief Resolves a full-forge replacement for a game archive path.
    ///
    /// @param gamePath Archive path passed to @c CreateFileA.
    /// @param redirectPath Receives the enabled mod archive path.
    /// @return @c true when the open should be redirected.
    [[nodiscard]] bool ResolveForgeFileRedirect(std::string_view gamePath, std::filesystem::path& redirectPath);

    /// @brief Returns forge entry patches for one archive.
    ///
    /// Used by the forge packer to build a temporary patched archive. The
    /// revision is captured under the same lock as the patches.
    [[nodiscard]] bool GetForgeArchivePatches(std::string_view archivePath, ForgePatchSnapshot& snapshot);

    /// @brief Stores the ASI location used to find the @c mods directory.
    ///
    /// Called from DllMain; no package parsing happens here.
    ///
    /// @param module ASI module handle.
    void Initialize(HMODULE module);

    /// @brief Ensures the forge redirect is installed and scans forge packages
    ///        before the game loads its first-frame assets.
    ///
    /// Called from the hook worker thread. Texture packages are scanned again
    /// later by @c Install once the DX9 device exists.
    void InstallForge();

    /// @brief Parses the mods directory and installs the texture and forge hooks.
    ///
    /// @param device Live Direct3D 9 device used to create replacement textures.
    void Install(IDirect3DDevice9* device);

    /// @brief Re-scans the mods directory and rebuilds the active replacement maps.
    void Rescan();

    /// @brief Uploads a few background-decoded replacements per frame.
    void Tick();

    /// @brief Drops texture-pointer state when the DX9 device is reset.
    void OnDeviceReset();

    /// @brief Rebinds state when the game recreates its D3D9 device.
    void UpdateDevice(IDirect3DDevice9* device);

    /// @brief Stops the background decoder and removes the forge hooks.
    void Shutdown();

    /// @brief Returns the most recently scanned mod list.
    [[nodiscard]] const std::vector<ModInfo>& Mods();

    /// @brief Enables or disables a mod by file name and persists the choice.
    void SetEnabled(std::string_view name, bool enabled);

    /// @brief Enables or disables every mod of one type below a folder path.
    ///
    /// @param folder Folder relative to the mods directory.
    /// @param enabled New enabled state.
    /// @param forgeMods @c true to target full and unpacked forge packages,
    ///                  @c false to target texture packages.
    void SetFolderEnabled(std::string_view folder, bool enabled, bool forgeMods);

    /// @brief Returns whether at least one enabled mod replaces textures or forge entries.
    [[nodiscard]] bool HasActiveMods();

    /// @brief Returns the directory scanned for mod packages.
    [[nodiscard]] std::filesystem::path ModsDirectory();

    /// @brief Logs a startup summary of discovered mods.
    void LogStatus();

    /// @brief Returns a replacement texture when @p texture matches an active mod.
    ///
    /// Called from the SetTexture hook on the render thread. Results are cached
    /// by texture pointer so hashing happens only once per texture.
    ///
    /// @param texture Texture the game is about to bind.
    /// @return Replacement texture, or @p texture when no mod applies.
    [[nodiscard]] IDirect3DBaseTexture9* ResolveTexture(IDirect3DBaseTexture9* texture);
} // namespace AltairFix::Game::ModLoader

#endif // ALTAIRFIX_GAME_MODLOADER_H
