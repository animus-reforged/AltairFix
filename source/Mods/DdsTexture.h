#ifndef ALTAIRFIX_GAME_DDSTEXTURE_H
#define ALTAIRFIX_GAME_DDSTEXTURE_H

#include <d3d9.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace AltairFix::Game::DdsTexture
{
    /// @brief CPU-side decoded image, ready for a quick DX9 upload.
    struct DecodedImage
    {
        bool dds = false;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        D3DFORMAT format = D3DFMT_UNKNOWN;
        std::vector<std::uint8_t> data;
    };

    /// @brief Decodes image bytes on the calling thread (WIC needs COM here).
    [[nodiscard]] bool Decode(const std::uint8_t* data, std::size_t size, DecodedImage& image);

    /// @brief Uploads a decoded image to a managed DX9 texture.
    [[nodiscard]] IDirect3DTexture9* CreateFromDecoded(IDirect3DDevice9* device, const DecodedImage& image);

    /// @brief Creates a managed DX9 2D texture from image file bytes.
    ///
    /// DDS data supports DXT1-DXT5 and the common uncompressed RGB/RGBA
    /// formats, including mip levels. PNG/JPEG/BMP data is decoded through
    /// Windows Imaging Component. This avoids a dependency on d3dx9.dll.
    ///
    /// @param device Device used to create the texture.
    /// @param data DDS file contents.
    /// @param size Number of bytes in @p data.
    /// @return The new texture, or @c nullptr when the DDS data is unsupported.
    [[nodiscard]] IDirect3DTexture9* Create(IDirect3DDevice9* device, const std::uint8_t* data, std::size_t size);
} // namespace AltairFix::Game::DdsTexture

#endif // ALTAIRFIX_GAME_DDSTEXTURE_H
