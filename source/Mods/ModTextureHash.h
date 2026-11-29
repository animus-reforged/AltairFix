#ifndef ALTAIRFIX_GAME_MODTEXTUREHASH_H
#define ALTAIRFIX_GAME_MODTEXTUREHASH_H

#include <d3d9.h>

#include <cstdint>

namespace AltairFix::Game::ModTextureHash
{
    /// @brief Hash values used to match a live texture against a mod entry.
    struct Hash
    {
        std::uint64_t crc64 = 0;
        std::uint32_t crc32 = 0;
    };

    /// @brief Computes the uMod/TexMod hashes of a 2D texture's top level.
    ///
    /// The CRC64 is calculated row by row using the real surface pitch. The
    /// CRC32 deliberately ignores the pitch and hashes a contiguous block,
    /// matching the historical TexMod behaviour that TPF manifests use.
    ///
    /// @param texture Texture to hash.
    /// @param hash Receives the computed values.
    /// @param needCrc64 Skip CRC64 when all active mods use 32-bit hashes.
    /// @return @c true when the texture surface could be locked and hashed.
    [[nodiscard]] bool Compute(IDirect3DTexture9* texture, Hash& hash, bool needCrc64 = true);
} // namespace AltairFix::Game::ModTextureHash

#endif // ALTAIRFIX_GAME_MODTEXTUREHASH_H
