#include "Mods/ModArchive.h"

#include "Mods/Deflate.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AltairFix::Game::ModArchive
{
    namespace
    {
        constexpr std::uint32_t TPF_XOR_DWORD = 0x3FA43FA4U;
        constexpr std::size_t EOCD_SIZE = 22U;

        /// Hard-coded password used by TexMod/uMod TPF archives. It is part of
        /// the file format, not a secret belonging to this program.
        constexpr std::array<char, 42> TPF_PASSWORD = {
            static_cast<char>(0x73), static_cast<char>(0x2A), static_cast<char>(0x63), static_cast<char>(0x7D), static_cast<char>(0x5F),
            static_cast<char>(0x0A), static_cast<char>(0xA6), static_cast<char>(0xBD), static_cast<char>(0x7D), static_cast<char>(0x65),
            static_cast<char>(0x7E), static_cast<char>(0x67), static_cast<char>(0x61), static_cast<char>(0x2A), static_cast<char>(0x7F),
            static_cast<char>(0x7F), static_cast<char>(0x74), static_cast<char>(0x61), static_cast<char>(0x67), static_cast<char>(0x5B),
            static_cast<char>(0x60), static_cast<char>(0x70), static_cast<char>(0x45), static_cast<char>(0x74), static_cast<char>(0x5C),
            static_cast<char>(0x22), static_cast<char>(0x74), static_cast<char>(0x5D), static_cast<char>(0x6E), static_cast<char>(0x6A),
            static_cast<char>(0x73), static_cast<char>(0x41), static_cast<char>(0x77), static_cast<char>(0x6E), static_cast<char>(0x46),
            static_cast<char>(0x47), static_cast<char>(0x77), static_cast<char>(0x49), static_cast<char>(0x0C), static_cast<char>(0x4B),
            static_cast<char>(0x46), static_cast<char>(0x6F),
        };

        struct RawEntry
        {
            std::string name;
            std::uint16_t flags = 0;
            std::uint16_t method = 0;
            std::uint32_t compressedSize = 0;
            std::uint32_t uncompressedSize = 0;
            std::uint64_t dataOffset = 0;
        };

        [[nodiscard]] std::uint16_t ReadU16(const std::vector<std::uint8_t>& data, std::size_t offset)
        {
            if (offset + 2U > data.size())
            {
                return 0;
            }
            return static_cast<std::uint16_t>(static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1U]) << 8U));
        }

        [[nodiscard]] std::uint32_t ReadU32(const std::vector<std::uint8_t>& data, std::size_t offset)
        {
            if (offset + 4U > data.size())
            {
                return 0;
            }
            return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(data[offset + 2U]) << 16U) | (static_cast<std::uint32_t>(data[offset + 3U]) << 24U);
        }

        [[nodiscard]] std::string LowerCase(std::string_view value)
        {
            std::string result(value);
            std::ranges::transform(result, result.begin(), [](unsigned char character) { return static_cast<char>(character | 0x20U); });
            return result;
        }

        [[nodiscard]] std::string NormalizeName(std::string_view name)
        {
            std::string result(name);
            std::ranges::replace(result, '\\', '/');
            while (result.starts_with("./") || result.starts_with('/'))
            {
                result.erase(result.begin(), result.begin() + (result.starts_with("./") ? 2 : 1));
            }
            return result;
        }

        [[nodiscard]] bool ParseHexHash(std::string_view text, std::uint64_t& hash)
        {
            if (text.starts_with("0x") || text.starts_with("0X"))
            {
                text.remove_prefix(2U);
            }
            if (text.empty())
            {
                return false;
            }
            const auto result = std::from_chars(text.data(), text.data() + text.size(), hash, 16);
            return result.ec == std::errc{} && result.ptr == text.data() + text.size();
        }

        [[nodiscard]] bool HashFromFileName(std::string_view name, std::uint64_t& hash)
        {
            const std::size_t slash = name.rfind('/');
            const std::string_view fileName = slash == std::string_view::npos ? name : name.substr(slash + 1U);
            const std::size_t dot = fileName.rfind('.');
            const std::string_view stem = dot == std::string_view::npos ? fileName : fileName.substr(0U, dot);
            const std::size_t underscore = stem.rfind('_');
            if (underscore == std::string_view::npos)
            {
                return false;
            }
            return ParseHexHash(stem.substr(underscore + 1U), hash);
        }

        /// @brief Returns the XOR byte for a position in a TPF file.
        [[nodiscard]] std::uint8_t XorByte(std::uint64_t position)
        {
            constexpr std::array<std::uint8_t, 4> bytes = {
                static_cast<std::uint8_t>(TPF_XOR_DWORD & 0xFFU),
                static_cast<std::uint8_t>((TPF_XOR_DWORD >> 8U) & 0xFFU),
                static_cast<std::uint8_t>((TPF_XOR_DWORD >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((TPF_XOR_DWORD >> 24U) & 0xFFU),
            };
            return bytes[position & 3U];
        }

        constexpr std::size_t MAX_PAYLOAD_SIZE = 512U * 1024U * 1024U;

        [[nodiscard]] std::vector<std::uint8_t> ReadRangeFrom(std::ifstream& stream, std::uint64_t offset, std::size_t size, bool xorEncoded)
        {
            if (!stream || size > MAX_PAYLOAD_SIZE)
            {
                return {};
            }
            stream.clear();
            stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            std::vector<std::uint8_t> bytes(size);
            stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
            bytes.resize(static_cast<std::size_t>(stream.gcount()));
            if (xorEncoded)
            {
                for (std::size_t i = 0; i < bytes.size(); ++i)
                {
                    bytes[i] ^= XorByte(offset + i);
                }
            }
            return bytes;
        }

        [[nodiscard]] std::vector<std::uint8_t> ReadRange(const std::filesystem::path& path, std::uint64_t offset, std::size_t size, bool xorEncoded)
        {
            std::ifstream stream(path, std::ios::binary);
            return ReadRangeFrom(stream, offset, size, xorEncoded);
        }

        [[nodiscard]] std::array<std::uint32_t, 256> BuildCrcTable()
        {
            std::array<std::uint32_t, 256> table{};
            for (std::uint32_t i = 0; i < 256U; ++i)
            {
                std::uint32_t value = i;
                for (int bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1U) != 0 ? (value >> 1U) ^ 0xEDB88320U : value >> 1U;
                }
                table[i] = value;
            }
            return table;
        }

        class ZipDecryptor
        {
        public:
            explicit ZipDecryptor(std::string_view password)
            {
                for (const char character : password)
                {
                    Update(static_cast<std::uint8_t>(character));
                }
            }

            void Decrypt(std::uint8_t* data, std::size_t size)
            {
                for (std::size_t i = 0; i < size; ++i)
                {
                    const std::uint32_t temp = m_key2 | 2U;
                    const auto mask = static_cast<std::uint8_t>((temp * (temp ^ 1U)) >> 8U);
                    const auto plain = static_cast<std::uint8_t>(data[i] ^ mask);
                    data[i] = plain;
                    Update(plain);
                }
            }

        private:
            void Update(std::uint8_t byte)
            {
                static const std::array<std::uint32_t, 256> table = BuildCrcTable();
                m_key0 = (m_key0 >> 8U) ^ table[(m_key0 ^ byte) & 0xFFU];
                m_key1 = ((m_key1 + (m_key0 & 0xFFU)) * 134775813U) + 1U;
                m_key2 = (m_key2 >> 8U) ^ table[(m_key2 ^ (m_key1 >> 24U)) & 0xFFU];
            }

            std::uint32_t m_key0 = 0x12345678U;
            std::uint32_t m_key1 = 0x23456789U;
            std::uint32_t m_key2 = 0x34567890U;
        };

        [[nodiscard]] std::vector<RawEntry> ReadDirectory(const std::filesystem::path& path, bool xorEncoded)
        {
            std::vector<RawEntry> entries;
            std::error_code error;
            const std::uint64_t fileSize = std::filesystem::file_size(path, error);
            if (error || fileSize < EOCD_SIZE)
            {
                return entries;
            }

            std::ifstream stream(path, std::ios::binary);
            const std::size_t tailSize = static_cast<std::size_t>(std::min<std::uint64_t>(fileSize, 65536U + EOCD_SIZE));
            const std::uint64_t tailOffset = fileSize - tailSize;
            const std::vector<std::uint8_t> tail = ReadRangeFrom(stream, tailOffset, tailSize, xorEncoded);
            if (tail.size() < EOCD_SIZE)
            {
                return entries;
            }
            std::size_t eocd = std::string_view::npos;
            for (std::size_t offset = tail.size() - EOCD_SIZE;; --offset)
            {
                if (ReadU32(tail, offset) == 0x06054B50U)
                {
                    eocd = offset;
                    break;
                }
                if (offset == 0U)
                {
                    break;
                }
            }
            if (eocd == std::string_view::npos)
            {
                return entries;
            }

            const std::uint64_t directoryOffset = ReadU32(tail, eocd + 16U);
            const std::size_t directorySize = ReadU32(tail, eocd + 12U);
            if (directorySize == 0U || directorySize > 64U * 1024U * 1024U)
            {
                return entries;
            }
            const std::vector<std::uint8_t> directory = ReadRangeFrom(stream, directoryOffset, directorySize, xorEncoded);

            std::size_t position = 0;
            const std::uint16_t count = ReadU16(tail, eocd + 10U);
            for (std::uint16_t index = 0; index < count; ++index)
            {
                if (position + 46U > directory.size() || ReadU32(directory, position) != 0x02014B50U)
                {
                    break;
                }
                RawEntry entry;
                entry.flags = ReadU16(directory, position + 8U);
                entry.method = ReadU16(directory, position + 10U);
                entry.compressedSize = ReadU32(directory, position + 20U);
                entry.uncompressedSize = ReadU32(directory, position + 24U);
                const std::size_t nameLength = ReadU16(directory, position + 28U);
                const std::size_t extraLength = ReadU16(directory, position + 30U);
                const std::size_t commentLength = ReadU16(directory, position + 32U);
                const std::uint64_t localOffset = ReadU32(directory, position + 42U);
                if (position + 46U + nameLength + extraLength + commentLength > directory.size())
                {
                    break;
                }
                entry.name = NormalizeName(std::string(reinterpret_cast<const char*>(directory.data() + position + 46U), nameLength));
                position += 46U + nameLength + extraLength + commentLength;

                const std::vector<std::uint8_t> local = ReadRangeFrom(stream, localOffset, 30U, xorEncoded);
                if (local.size() == 30U && ReadU32(local, 0U) == 0x04034B50U)
                {
                    const std::uint64_t dataStart = localOffset + 30U + ReadU16(local, 26U) + ReadU16(local, 28U);
                    entry.dataOffset = dataStart;
                    entries.push_back(std::move(entry));
                }
            }
            return entries;
        }

        [[nodiscard]] bool IsImageName(std::string_view name)
        {
            const std::size_t dot = name.rfind('.');
            if (dot == std::string_view::npos)
            {
                return false;
            }
            const std::string extension = LowerCase(name.substr(dot + 1U));
            return extension == "dds" || extension == "png" || extension == "tga" || extension == "bmp" || extension == "jpg" || extension == "jpeg" ||
                   extension == "ppm";
        }

        [[nodiscard]] std::vector<std::uint8_t> ReadManifest(const std::filesystem::path& path, const std::vector<RawEntry>& raw, bool xorEncoded,
                                                             std::string_view password)
        {
            const auto found = std::ranges::find_if(raw, [](const RawEntry& entry) { return entry.name == "texmod.def"; });
            if (found == raw.end())
            {
                return {};
            }
            std::vector<std::uint8_t> payload = ReadRange(path, found->dataOffset, found->compressedSize, xorEncoded);
            std::vector<std::uint8_t> output;
            if ((found->flags & 1U) != 0U)
            {
                if (payload.size() < 12U)
                {
                    return {};
                }
                ZipDecryptor decryptor(password);
                decryptor.Decrypt(payload.data(), payload.size());
                payload.erase(payload.begin(), payload.begin() + 12);
            }
            if (found->method == 0U)
            {
                output = std::move(payload);
            }
            else if (found->method == 8U)
            {
                (void)Deflate::Inflate(payload.data(), payload.size(), output);
            }
            return output;
        }
    } // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - manifest and fallback
    Package Parse(const std::filesystem::path& path)
    {
        Package package;
        const std::string extension = LowerCase(path.extension().string());
        const bool xorEncoded = extension == ".tpf";
        const std::string password = xorEncoded ? std::string(TPF_PASSWORD.data(), TPF_PASSWORD.size()) : std::string{};

        if (extension == ".tpf" || extension == ".zip")
        {
            const std::vector<RawEntry> raw = ReadDirectory(path, xorEncoded);
            if (raw.empty())
            {
                package.error = "could not read ZIP directory";
                return package;
            }

            const std::filesystem::path& packagePath = path;
            const auto makeEntry = [&](const RawEntry& source, std::uint64_t hash, std::string name)
            {
                Entry entry;
                entry.hash = hash;
                entry.name = std::move(name);
                entry.packagePath = packagePath;
                entry.dataOffset = source.dataOffset;
                entry.compressedSize = source.compressedSize;
                entry.uncompressedSize = source.uncompressedSize;
                entry.method = source.method;
                entry.encrypted = (source.flags & 1U) != 0U;
                entry.xorEncoded = xorEncoded;
                entry.password = password;
                return entry;
            };

            const std::vector<std::uint8_t> manifest = ReadManifest(path, raw, xorEncoded, password);
            std::vector<std::pair<std::string, std::uint64_t>> manifestEntries;
            const std::string_view text(reinterpret_cast<const char*>(manifest.data()), manifest.size());
            std::size_t start = 0;
            while (start < text.size())
            {
                std::size_t end = text.find('\n', start);
                if (end == std::string_view::npos)
                {
                    end = text.size();
                }
                std::string_view line = text.substr(start, end - start);
                start = end + 1U;
                if (!line.empty() && line.back() == '\r')
                {
                    line.remove_suffix(1U);
                }
                const std::size_t separator = line.find('|');
                if (separator == std::string_view::npos)
                {
                    continue;
                }
                std::uint64_t hash = 0;
                if (!ParseHexHash(line.substr(0U, separator), hash))
                {
                    continue;
                }
                manifestEntries.emplace_back(NormalizeName(line.substr(separator + 1U)), hash);
            }

            if (!manifestEntries.empty())
            {
                // uMod activates only the textures named by texmod.def.
                for (const auto& [name, hash] : manifestEntries)
                {
                    const auto source = std::ranges::find_if(raw, [&name](const RawEntry& item) { return item.name == name; });
                    if (source != raw.end())
                    {
                        package.entries.push_back(makeEntry(*source, hash, name));
                    }
                }
            }
            else
            {
                for (const RawEntry& item : raw)
                {
                    std::uint64_t hash = 0;
                    if (IsImageName(item.name) && HashFromFileName(item.name, hash))
                    {
                        package.entries.push_back(makeEntry(item, hash, item.name));
                    }
                }
            }
        }
        else
        {
            if (!IsImageName(path.filename().string()))
            {
                package.error = "unsupported image extension";
                return package;
            }
            Entry entry;
            entry.name = path.filename().string();
            entry.packagePath = path;
            std::error_code sizeError;
            const std::uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
            if (sizeError || fileSize > 0xFFFFFFFFULL)
            {
                package.error = "could not determine file size";
                return package;
            }
            entry.compressedSize = static_cast<std::uint32_t>(fileSize);
            entry.uncompressedSize = entry.compressedSize;
            if (!HashFromFileName(entry.name, entry.hash))
            {
                package.error = "filename has no hexadecimal hash";
                return package;
            }
            package.entries.push_back(std::move(entry));
        }

        if (package.entries.empty())
        {
            package.error = "no usable textures found";
        }
        return package;
    }

    bool Extract(const Entry& entry, std::vector<std::uint8_t>& output)
    {
        if (entry.dataOffset == 0U && !entry.xorEncoded)
        {
            std::ifstream stream(entry.packagePath, std::ios::binary);
            if (!stream)
            {
                return false;
            }
            output.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            return !output.empty();
        }

        std::vector<std::uint8_t> payload = ReadRange(entry.packagePath, entry.dataOffset, entry.compressedSize, entry.xorEncoded);
        if (payload.empty())
        {
            return false;
        }
        if (entry.encrypted)
        {
            if (payload.size() < 12U)
            {
                return false;
            }
            ZipDecryptor decryptor(entry.password);
            decryptor.Decrypt(payload.data(), payload.size());
            payload.erase(payload.begin(), payload.begin() + 12);
        }
        if (entry.method == 0U)
        {
            output = std::move(payload);
        }
        else if (entry.method == 8U)
        {
            if (!Deflate::Inflate(payload.data(), payload.size(), output))
            {
                return false;
            }
        }
        else
        {
            return false;
        }
        return entry.uncompressedSize == 0U || output.size() == entry.uncompressedSize;
    }
} // namespace AltairFix::Game::ModArchive
