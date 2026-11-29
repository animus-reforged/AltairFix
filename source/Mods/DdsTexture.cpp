#include "Mods/DdsTexture.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace AltairFix::Game::DdsTexture
{
    namespace
    {
        constexpr std::size_t HEADER_SIZE = 128U;
        constexpr std::uint32_t DDSD_MIPMAPCOUNT = 0x00020000U;
        constexpr std::uint32_t DDPF_FOURCC = 0x00000004U;
        constexpr std::uint32_t DDPF_RGB = 0x00000040U;
        constexpr std::uint32_t DDPF_ALPHAPIXELS = 0x00000001U;

        [[nodiscard]] std::uint32_t U32(const std::uint8_t* data, std::size_t offset)
        {
            std::uint32_t value = 0;
            std::memcpy(&value, data + offset, sizeof(value));
            return value;
        }

        [[nodiscard]] bool FourCCIs(const std::uint8_t* data, std::size_t offset, std::string_view code)
        {
            return std::memcmp(data + offset, code.data(), code.size()) == 0;
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - format table
        [[nodiscard]] bool ResolveFormat(const std::uint8_t* header, D3DFORMAT& format, int& bits)
        {
            const std::uint32_t pixelFlags = U32(header, 80U);
            if ((pixelFlags & DDPF_FOURCC) != 0U)
            {
                if (FourCCIs(header, 84U, "DXT1"))
                {
                    format = D3DFMT_DXT1;
                    bits = 4;
                    return true;
                }
                if (FourCCIs(header, 84U, "DXT2"))
                {
                    format = D3DFMT_DXT2;
                    bits = 8;
                    return true;
                }
                if (FourCCIs(header, 84U, "DXT3"))
                {
                    format = D3DFMT_DXT3;
                    bits = 8;
                    return true;
                }
                if (FourCCIs(header, 84U, "DXT4"))
                {
                    format = D3DFMT_DXT4;
                    bits = 8;
                    return true;
                }
                if (FourCCIs(header, 84U, "DXT5"))
                {
                    format = D3DFMT_DXT5;
                    bits = 8;
                    return true;
                }
                return false;
            }

            if ((pixelFlags & DDPF_RGB) == 0U)
            {
                return false;
            }
            const std::uint32_t bitCount = U32(header, 88U);
            const std::uint32_t red = U32(header, 92U);
            const std::uint32_t green = U32(header, 96U);
            const std::uint32_t blue = U32(header, 100U);
            const std::uint32_t alpha = U32(header, 104U);

            if (bitCount == 32U)
            {
                if ((pixelFlags & DDPF_ALPHAPIXELS) != 0U && alpha == 0xFF000000U && red == 0x00FF0000U && green == 0x0000FF00U && blue == 0x000000FFU)
                {
                    format = D3DFMT_A8R8G8B8;
                }
                else if ((pixelFlags & DDPF_ALPHAPIXELS) != 0U && alpha == 0x000000FFU && red == 0x00FF0000U && green == 0x0000FF00U && blue == 0xFF000000U)
                {
                    format = D3DFMT_A8B8G8R8;
                }
                else
                {
                    format = D3DFMT_X8R8G8B8;
                }
                bits = 32;
                return true;
            }
            if (bitCount == 24U)
            {
                format = D3DFMT_R8G8B8;
                bits = 24;
                return true;
            }
            if (bitCount == 16U)
            {
                if (red == 0xF800U && green == 0x07E0U && blue == 0x001FU)
                {
                    format = D3DFMT_R5G6B5;
                }
                else if ((pixelFlags & DDPF_ALPHAPIXELS) != 0U && alpha == 0x8000U)
                {
                    format = D3DFMT_A1R5G5B5;
                }
                else
                {
                    format = D3DFMT_X1R5G5B5;
                }
                bits = 16;
                return true;
            }
            if (bitCount == 8U)
            {
                format = D3DFMT_L8;
                bits = 8;
                return true;
            }
            return false;
        }

        [[nodiscard]] bool IsCompressed(D3DFORMAT format)
        {
            return format >= D3DFMT_DXT1 && format <= D3DFMT_DXT5;
        }

        /// @brief Decodes PNG/JPEG/BMP data through Windows Imaging Component.
        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - sequential COM setup
        [[nodiscard]] bool DecodeWic(const std::uint8_t* data, std::size_t size, DecodedImage& image)
        {
            thread_local bool comInitialized = false;
            if (!comInitialized)
            {
                comInitialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
            }
            if (!comInitialized)
            {
                return false;
            }

            // WIC objects are apartment-scoped, so each thread owns its factory.
            thread_local IWICImagingFactory* factory = nullptr;
            if (factory == nullptr &&
                (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) ||
                 factory == nullptr))
            {
                return false;
            }

            IWICStream* stream = nullptr;
            IWICBitmapDecoder* decoder = nullptr;
            IWICBitmapFrameDecode* frame = nullptr;
            IWICFormatConverter* converter = nullptr;
            bool decoded = false;

            do
            {
                if (FAILED(factory->CreateStream(&stream)) || stream == nullptr ||
                    FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size))))
                {
                    break;
                }
                if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) || decoder == nullptr)
                {
                    break;
                }
                if (FAILED(decoder->GetFrame(0, &frame)) || frame == nullptr)
                {
                    break;
                }
                if (FAILED(factory->CreateFormatConverter(&converter)) || converter == nullptr)
                {
                    break;
                }
                if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                {
                    break;
                }

                UINT width = 0;
                UINT height = 0;
                if (FAILED(converter->GetSize(&width, &height)) || width == 0U || height == 0U || width > 16384U || height > 16384U)
                {
                    break;
                }

                image.width = width;
                image.height = height;
                image.format = D3DFMT_A8R8G8B8;
                image.dds = false;
                image.data.resize(static_cast<std::size_t>(width) * height * 4U);
                const UINT stride = width * 4U;
                if (FAILED(converter->CopyPixels(nullptr, stride, stride * height, image.data.data())))
                {
                    break;
                }
                decoded = true;
            } while (false);

            if (converter != nullptr)
            {
                converter->Release();
            }
            if (frame != nullptr)
            {
                frame->Release();
            }
            if (decoder != nullptr)
            {
                decoder->Release();
            }
            if (stream != nullptr)
            {
                stream->Release();
            }
            return decoded;
        }
    } // namespace

    bool Decode(const std::uint8_t* data, std::size_t size, DecodedImage& image)
    {
        if (data == nullptr || size < 4U)
        {
            return false;
        }
        if (std::memcmp(data, "DDS ", 4U) == 0)
        {
            image.dds = true;
            image.data.assign(data, data + size);
            return true;
        }
        return DecodeWic(data, size, image);
    }

    // NOLINTNEXTLINE(misc-no-recursion) - DDS path reuses Create
    IDirect3DTexture9* CreateFromDecoded(IDirect3DDevice9* device, const DecodedImage& image)
    {
        if (device == nullptr || image.data.empty())
        {
            return nullptr;
        }
        if (image.dds)
        {
            return Create(device, image.data.data(), image.data.size());
        }
        if (image.width == 0U || image.height == 0U)
        {
            return nullptr;
        }

        IDirect3DTexture9* texture = nullptr;
        if (FAILED(device->CreateTexture(image.width, image.height, 1, 0, image.format, D3DPOOL_MANAGED, &texture, nullptr)))
        {
            return nullptr;
        }
        D3DLOCKED_RECT locked{};
        if (FAILED(texture->LockRect(0, &locked, nullptr, 0)))
        {
            texture->Release();
            return nullptr;
        }
        auto* const destination = static_cast<std::uint8_t*>(locked.pBits);
        const std::size_t stride = static_cast<std::size_t>(image.width) * 4U;
        const std::size_t pitch = locked.Pitch > 0 ? static_cast<std::size_t>(locked.Pitch) : stride;
        for (std::uint32_t row = 0; row < image.height; ++row)
        {
            std::memcpy(destination + (static_cast<std::size_t>(row) * pitch), image.data.data() + (static_cast<std::size_t>(row) * stride), stride);
        }
        texture->UnlockRect(0);
        return texture;
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - mip level loop
    // NOLINTNEXTLINE(misc-no-recursion, readability-function-cognitive-complexity) - mip loop and decode fallback
    IDirect3DTexture9* Create(IDirect3DDevice9* device, const std::uint8_t* data, std::size_t size)
    {
        if (device == nullptr || data == nullptr || size < HEADER_SIZE)
        {
            return nullptr;
        }
        if (std::memcmp(data, "DDS ", 4U) != 0)
        {
            DecodedImage image;
            return Decode(data, size, image) ? CreateFromDecoded(device, image) : nullptr;
        }
        if (U32(data, 4U) != 124U)
        {
            return nullptr;
        }

        const std::uint32_t width = U32(data, 16U);
        const std::uint32_t height = U32(data, 12U);
        if (width == 0U || height == 0U || width > 16384U || height > 16384U)
        {
            return nullptr;
        }

        D3DFORMAT format = D3DFMT_UNKNOWN;
        int bits = 0;
        if (!ResolveFormat(data, format, bits))
        {
            return nullptr;
        }

        std::uint32_t levels = 1U;
        if ((U32(data, 8U) & DDSD_MIPMAPCOUNT) != 0U)
        {
            levels = U32(data, 28U);
        }
        levels = std::clamp(levels, 1U, 15U);

        std::size_t offset = HEADER_SIZE;
        if (FourCCIs(data, 84U, "DX10"))
        {
            // DX10 extended header is not supported by the DX9 loader.
            return nullptr;
        }

        IDirect3DTexture9* texture = nullptr;
        if (FAILED(device->CreateTexture(width, height, levels, 0, format, D3DPOOL_MANAGED, &texture, nullptr)))
        {
            return nullptr;
        }

        const bool compressed = IsCompressed(format);
        for (std::uint32_t level = 0; level < levels; ++level)
        {
            const std::uint32_t levelWidth = std::max(1U, width >> level);
            const std::uint32_t levelHeight = std::max(1U, height >> level);
            std::size_t rowBytes = 0;
            std::uint32_t rows = levelHeight;
            if (compressed)
            {
                rows = std::max(1U, (levelHeight + 3U) / 4U);
                rowBytes = static_cast<std::size_t>(std::max(1U, (levelWidth + 3U) / 4U)) * (format == D3DFMT_DXT1 ? 8U : 16U);
            }
            else
            {
                rowBytes = ((static_cast<std::size_t>(levelWidth) * static_cast<std::size_t>(bits)) + 7U) / 8U;
            }

            D3DLOCKED_RECT locked{};
            if (FAILED(texture->LockRect(level, &locked, nullptr, 0)))
            {
                texture->Release();
                return nullptr;
            }
            auto* const destination = static_cast<std::uint8_t*>(locked.pBits);
            const std::size_t pitch = locked.Pitch > 0 ? static_cast<std::size_t>(locked.Pitch) : rowBytes;
            for (std::uint32_t row = 0; row < rows; ++row)
            {
                const std::size_t required = offset + rowBytes;
                if (required > size)
                {
                    texture->UnlockRect(level);
                    texture->Release();
                    return nullptr;
                }
                std::memcpy(destination + (static_cast<std::size_t>(row) * pitch), data + offset, std::min(rowBytes, pitch));
                offset += rowBytes;
            }
            texture->UnlockRect(level);
        }

        return texture;
    }
} // namespace AltairFix::Game::DdsTexture
