#ifndef ALTAIRFIX_GAME_MODLOADER_H
#define ALTAIRFIX_GAME_MODLOADER_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "Mods/ModArchive.h"

#include <d3d9.h>
#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace AltairFix::Game::ModLoader
{
    /// @brief One discovered mod package.
    struct ModInfo
    {
        std::string name;
        std::string path;
        bool enabled = false;
        std::size_t textureCount = 0;
        std::string error;
        std::vector<ModArchive::Entry> entries;
    };

    /// @brief Stores the ASI location used to find the @c mods directory.
    ///
    /// Called from DllMain; no package parsing happens here.
    ///
    /// @param module ASI module handle.
    void Initialize(HMODULE module);

    /// @brief Parses the mods directory and installs the texture hook.
    ///
    /// @param device Live Direct3D 9 device used to create replacement textures.
    void Install(IDirect3DDevice9* device);

    /// @brief Re-scans the mods directory and rebuilds the active texture map.
    void Rescan();

    /// @brief Uploads a few background-decoded replacements per frame.
    void Tick();

    /// @brief Drops texture-pointer state when the DX9 device is reset.
    void OnDeviceReset();

    /// @brief Rebinds state when the game recreates its D3D9 device.
    void UpdateDevice(IDirect3DDevice9* device);

    /// @brief Stops the background decoder at process shutdown.
    void Shutdown();

    /// @brief Returns the most recently scanned mod list.
    [[nodiscard]] const std::vector<ModInfo>& Mods();

    /// @brief Enables or disables a mod by file name and persists the choice.
    void SetEnabled(std::string_view name, bool enabled);

    /// @brief Enables or disables every mod below a folder path.
    void SetFolderEnabled(std::string_view folder, bool enabled);

    /// @brief Returns whether at least one enabled mod has replacement textures.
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
