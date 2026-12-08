#include "Mods/ForgeDataFile.h"

#include "Mods/Lzo.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <utility>

namespace AltairFix::Game::ForgeDataFile
{
    namespace
    {
        constexpr std::uint64_t DATA_FILE_MAGIC = 0x1004FA9957FBAA33ULL;
        constexpr std::uint32_t LZO1X_ALGORITHM = 1;
        constexpr std::uint32_t DEFAULT_BLOCK_SIZE = 32768;
        constexpr std::size_t MAX_DATA_FILE_HEADER = 15;
        constexpr std::size_t RECORD_FIXED_HEADER = 8;

        struct CompressedBlockInfo
        {
            std::int16_t version = 0;
            std::uint8_t algorithm = 0;
            std::uint32_t blockSize = DEFAULT_BLOCK_SIZE;
            bool tocMode = true;
        };

        struct Record
        {
            std::uint32_t index = 0;
            std::uint32_t type = 0;
            std::uint32_t dataSize = 0;
            std::size_t start = 0;
            std::size_t nameStart = 0;
            std::size_t headerStart = 0;
            std::size_t end = 0;
        };

        [[nodiscard]] std::uint16_t ReadU16(const std::uint8_t* data, std::size_t offset)
        {
            return static_cast<std::uint16_t>(static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1U]) << 8U));
        }

        [[nodiscard]] std::uint32_t ReadU32(const std::uint8_t* data, std::size_t offset)
        {
            return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(data[offset + 2U]) << 16U) | (static_cast<std::uint32_t>(data[offset + 3U]) << 24U);
        }

        [[nodiscard]] std::uint64_t ReadU64(const std::uint8_t* data, std::size_t offset)
        {
            return static_cast<std::uint64_t>(ReadU32(data, offset)) | (static_cast<std::uint64_t>(ReadU32(data, offset + 4U)) << 32U);
        }

        void AppendU16(std::vector<std::uint8_t>& data, std::uint16_t value)
        {
            const auto wide = static_cast<std::uint32_t>(value);
            data.push_back(static_cast<std::uint8_t>(wide & 0xFFU));
            data.push_back(static_cast<std::uint8_t>((wide >> 8U) & 0xFFU));
        }

        void AppendU32(std::vector<std::uint8_t>& data, std::uint32_t value)
        {
            data.push_back(static_cast<std::uint8_t>(value & 0xFFU));
            data.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
            data.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
            data.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
        }

        void AppendU64(std::vector<std::uint8_t>& data, std::uint64_t value)
        {
            AppendU32(data, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
            AppendU32(data, static_cast<std::uint32_t>(value >> 32U));
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - binary block format
        [[nodiscard]] bool ReadCompressedBlock(const std::vector<std::uint8_t>& data, std::size_t offset, std::vector<std::uint8_t>& output,
                                               std::size_t& endOffset, CompressedBlockInfo& info, std::string& error)
        {
            if (offset > data.size() || data.size() - offset < MAX_DATA_FILE_HEADER)
            {
                error = "truncated .data block header";
                return false;
            }

            if (ReadU64(data.data(), offset) != DATA_FILE_MAGIC)
            {
                error = "invalid .data block magic";
                return false;
            }
            info.version = static_cast<std::int16_t>(ReadU16(data.data(), offset + 8U));
            info.algorithm = data[offset + 10U];
            const std::uint32_t flags = ReadU32(data.data(), offset + 11U);
            info.blockSize = flags & 0x7FFFFFFFU;
            info.tocMode = (flags >> 31U) != 0U;
            if (info.blockSize == 0U || info.blockSize > 0x7FFFFFFFU)
            {
                error = "invalid .data block size";
                return false;
            }

            std::size_t position = offset + MAX_DATA_FILE_HEADER;
            output.clear();
            if (info.tocMode)
            {
                if (position + 2U > data.size())
                {
                    error = "truncated .data block table";
                    return false;
                }
                const std::uint32_t blockCount = ReadU16(data.data(), position);
                position += 2U;
                const std::size_t infoSize = info.version == 1 ? 4U : 8U;
                if (position + (static_cast<std::size_t>(blockCount) * infoSize) > data.size())
                {
                    error = "truncated .data block table";
                    return false;
                }

                std::vector<std::pair<std::uint32_t, std::uint32_t>> blocks;
                blocks.reserve(blockCount);
                std::uint64_t totalSize = 0;
                for (std::uint32_t index = 0; index < blockCount; ++index)
                {
                    std::uint32_t uncompressedSize = 0;
                    std::uint32_t compressedSize = 0;
                    if (info.version == 1)
                    {
                        uncompressedSize = ReadU16(data.data(), position);
                        compressedSize = ReadU16(data.data(), position + 2U);
                        position += 4U;
                    }
                    else
                    {
                        uncompressedSize = ReadU32(data.data(), position);
                        compressedSize = ReadU32(data.data(), position + 4U);
                        position += 8U;
                    }
                    if (compressedSize > data.size() - position || totalSize + uncompressedSize > std::numeric_limits<std::uint32_t>::max())
                    {
                        error = "invalid .data block sizes";
                        return false;
                    }
                    blocks.emplace_back(uncompressedSize, compressedSize);
                    totalSize += uncompressedSize;
                }

                try
                {
                    output.resize(static_cast<std::size_t>(totalSize));
                }
                catch (...)
                {
                    error = "could not allocate .data block";
                    return false;
                }

                std::size_t outputOffset = 0;
                for (const auto& [uncompressedSize, compressedSize] : blocks)
                {
                    if (position + 4U > data.size() || compressedSize > data.size() - position - 4U)
                    {
                        error = "truncated .data block";
                        return false;
                    }
                    position += 4U; // checksum, not validated by the game
                    const std::uint8_t* compressed = data.data() + position;
                    std::uint8_t* destination = output.data() + outputOffset;
                    if (compressedSize == uncompressedSize)
                    {
                        std::copy(compressed, compressed + compressedSize, destination);
                    }
                    else if (info.algorithm == LZO1X_ALGORITHM)
                    {
                        std::size_t written = 0;
                        if (!Lzo::Decompress(compressed, compressedSize, destination, uncompressedSize, written) || written != uncompressedSize)
                        {
                            error = "LZO decompression failed";
                            return false;
                        }
                    }
                    else
                    {
                        error = "unsupported .data compression algorithm";
                        return false;
                    }
                    position += compressedSize;
                    outputOffset += uncompressedSize;
                }
            }
            else
            {
                while (position < data.size() && (data[position] == 0U || data[position] == 1U))
                {
                    const bool compressed = data[position++] != 0U;
                    std::uint32_t compressedSize = 0;
                    std::uint32_t uncompressedSize = 0;
                    if (compressed)
                    {
                        if (position + 12U > data.size())
                        {
                            error = "truncated .data block";
                            return false;
                        }
                        uncompressedSize = ReadU32(data.data(), position);
                        compressedSize = ReadU32(data.data(), position + 4U);
                        position += 12U; // sizes and checksum
                    }
                    else
                    {
                        if (position + 4U > data.size())
                        {
                            error = "truncated .data block";
                            return false;
                        }
                        compressedSize = ReadU32(data.data(), position);
                        uncompressedSize = compressedSize;
                        position += 4U;
                    }
                    if (compressedSize > data.size() - position)
                    {
                        error = "truncated .data block";
                        return false;
                    }
                    if (uncompressedSize > info.blockSize)
                    {
                        error = "invalid .data block size";
                        return false;
                    }
                    const std::uint64_t newOutputSize = static_cast<std::uint64_t>(output.size()) + uncompressedSize;
                    if (newOutputSize > std::numeric_limits<std::size_t>::max())
                    {
                        error = "uncompressed .data block is too large";
                        return false;
                    }
                    const std::size_t outputOffset = output.size();
                    try
                    {
                        output.resize(static_cast<std::size_t>(newOutputSize));
                    }
                    catch (...)
                    {
                        error = "could not allocate .data block";
                        return false;
                    }
                    if (uncompressedSize == compressedSize)
                    {
                        std::copy(data.data() + position, data.data() + position + compressedSize, output.data() + outputOffset);
                    }
                    else if (info.algorithm == LZO1X_ALGORITHM)
                    {
                        std::size_t written = 0;
                        if (!Lzo::Decompress(data.data() + position, compressedSize, output.data() + outputOffset, uncompressedSize, written) ||
                            written != uncompressedSize)
                        {
                            error = "LZO decompression failed";
                            return false;
                        }
                    }
                    else
                    {
                        error = "unsupported .data compression algorithm";
                        return false;
                    }
                    position += compressedSize;
                }
            }

            endOffset = position;
            return true;
        }

        [[nodiscard]] bool ParseModHeaderSize(const std::vector<std::uint8_t>& file, std::uint32_t& headerSize, std::string& error)
        {
            if (file.empty())
            {
                error = "empty resource file";
                return false;
            }
            if (file[0] != 1U)
            {
                headerSize = 1;
                return true;
            }
            if (file.size() < 8U)
            {
                error = "truncated resource header";
                return false;
            }
            const std::uint32_t count = ReadU32(file.data(), 4U);
            if (count > (std::numeric_limits<std::uint32_t>::max() - 8U) / 12U)
            {
                error = "invalid resource header";
                return false;
            }
            headerSize = (count * 12U) + 8U;
            if (headerSize > file.size())
            {
                error = "truncated resource header";
                return false;
            }
            return true;
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - resource stream format
        [[nodiscard]] bool ParseRecords(const std::vector<std::uint8_t>& stream, std::uint32_t count, std::vector<Record>& records, std::string& error)
        {
            std::size_t position = 0;
            records.clear();
            records.reserve(count);
            for (std::uint32_t index = 0; index < count; ++index)
            {
                Record record;
                record.index = index;
                record.start = position;
                if (position + RECORD_FIXED_HEADER > stream.size())
                {
                    error = "truncated resource record";
                    return false;
                }
                record.type = ReadU32(stream.data(), position);
                record.dataSize = ReadU32(stream.data(), position + 4U);
                const std::uint32_t nameLength = ReadU32(stream.data(), position + 4U + 4U);
                position += RECORD_FIXED_HEADER;
                record.nameStart = position;

                std::uint32_t length = nameLength & 0x3FFFFFFFU;
                const bool encrypted = ((nameLength & 0x7FFFFFFFU) >> 30U) != 0U;
                if (encrypted)
                {
                    length = (length + 15U) & ~15U;
                }
                if (position + 4U > stream.size() || length > stream.size() - position - 4U)
                {
                    error = "truncated resource name";
                    return false;
                }
                position += 4U + length;

                record.headerStart = position;
                if (position >= stream.size())
                {
                    error = "truncated resource header";
                    return false;
                }
                std::uint32_t headerSize = 1;
                if (stream[position] == 1U)
                {
                    if (position + 8U > stream.size())
                    {
                        error = "truncated resource header";
                        return false;
                    }
                    const std::uint32_t headerCount = ReadU32(stream.data(), position + 4U);
                    if (headerCount > (std::numeric_limits<std::uint32_t>::max() - 8U) / 12U)
                    {
                        error = "invalid resource header";
                        return false;
                    }
                    headerSize = (headerCount * 12U) + 8U;
                    if (headerSize > stream.size() - position)
                    {
                        error = "truncated resource header";
                        return false;
                    }
                }
                position += headerSize;
                if (record.dataSize > stream.size() - position)
                {
                    error = "truncated resource data";
                    return false;
                }
                position += record.dataSize;
                record.end = position;
                records.push_back(record);
            }

            if (position != stream.size())
            {
                error = "unexpected trailing resource data";
                return false;
            }
            return true;
        }

        [[nodiscard]] bool ReadResourceFile(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes, std::string& error)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                error = "could not open resource file";
                return false;
            }
            bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            if (bytes.empty())
            {
                error = "empty resource file";
                return false;
            }
            return true;
        }

        [[nodiscard]] bool BuildCompressedBlock(const std::vector<std::uint8_t>& stream, const CompressedBlockInfo& info, std::vector<std::uint8_t>& output,
                                                std::string& error)
        {
            const std::uint32_t blockSize = info.blockSize == 0U ? DEFAULT_BLOCK_SIZE : info.blockSize;
            if (info.version == 1 && blockSize > 0xFFFFU)
            {
                error = "cannot write .data version 1 block larger than 64 KiB";
                return false;
            }
            const std::size_t blockCount = (stream.size() + blockSize - 1U) / blockSize;
            if (blockCount > 0xFFFFU)
            {
                error = "too many .data blocks";
                return false;
            }

            output.clear();
            AppendU64(output, DATA_FILE_MAGIC);
            AppendU16(output, static_cast<std::uint16_t>(info.version));
            output.push_back(info.algorithm);
            AppendU32(output, blockSize | (info.tocMode ? 0x80000000U : 0U));

            if (info.tocMode)
            {
                AppendU16(output, static_cast<std::uint16_t>(blockCount));
                for (std::size_t index = 0; index < blockCount; ++index)
                {
                    const std::size_t offset = index * blockSize;
                    const std::size_t length = std::min<std::size_t>(blockSize, stream.size() - offset);
                    if (info.version == 1)
                    {
                        AppendU16(output, static_cast<std::uint16_t>(length));
                        AppendU16(output, static_cast<std::uint16_t>(length));
                    }
                    else
                    {
                        AppendU32(output, static_cast<std::uint32_t>(length));
                        AppendU32(output, static_cast<std::uint32_t>(length));
                    }
                }
                for (std::size_t index = 0; index < blockCount; ++index)
                {
                    const std::size_t offset = index * blockSize;
                    const std::size_t length = std::min<std::size_t>(blockSize, stream.size() - offset);
                    AppendU32(output, 0);
                    output.insert(output.end(),
                                  stream.begin() + static_cast<std::ptrdiff_t>(offset),
                                  stream.begin() + static_cast<std::ptrdiff_t>(offset + length));
                }
            }
            else
            {
                for (std::size_t index = 0; index < blockCount; ++index)
                {
                    const std::size_t offset = index * blockSize;
                    const std::size_t length = std::min<std::size_t>(blockSize, stream.size() - offset);
                    output.push_back(0);
                    AppendU32(output, static_cast<std::uint32_t>(length));
                    output.insert(output.end(),
                                  stream.begin() + static_cast<std::ptrdiff_t>(offset),
                                  stream.begin() + static_cast<std::ptrdiff_t>(offset + length));
                }
            }
            return true;
        }
    } // namespace

    bool BuildPatched(const std::filesystem::path& baseArchive, const ForgeArchive::Entry& baseEntry, const std::vector<ResourcePatch>& patches,
                      std::vector<std::uint8_t>& output, std::string& error)
    {
        if (baseEntry.length == 0U)
        {
            error = "empty base .data entry";
            return false;
        }

        std::vector<std::uint8_t> original;
        try
        {
            original.resize(baseEntry.length);
        }
        catch (...)
        {
            error = "could not allocate base .data entry";
            return false;
        }
        if (!ForgeArchive::Read(baseArchive, baseEntry, 0, baseEntry.length, original.data()))
        {
            error = "could not read base .data entry";
            return false;
        }
        return BuildPatchedFromBytes(original.data(), original.size(), patches, output, error);
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - container and table rebuild
    bool BuildPatchedFromBytes(const std::uint8_t* original, std::size_t originalSize, const std::vector<ResourcePatch>& patches,
                               std::vector<std::uint8_t>& output, std::string& error)
    {
        if (original == nullptr || originalSize < MAX_DATA_FILE_HEADER)
        {
            error = "empty .data container";
            return false;
        }

        std::vector<std::uint8_t> source;
        try
        {
            source.assign(original, original + originalSize);
        }
        catch (...)
        {
            error = "could not copy .data container";
            return false;
        }
        std::vector<std::uint8_t> metadata;
        std::size_t firstEnd = 0;
        CompressedBlockInfo firstInfo;
        // NOLINTNEXTLINE(readability-suspicious-call-argument) - input and decompressed output
        if (!ReadCompressedBlock(source, 0, metadata, firstEnd, firstInfo, error))
        {
            return false;
        }
        std::vector<std::uint8_t> stream;
        std::size_t secondEnd = 0;
        CompressedBlockInfo secondInfo;
        if (!ReadCompressedBlock(source, firstEnd, stream, secondEnd, secondInfo, error))
        {
            return false;
        }
        if (metadata.size() < 2U)
        {
            error = "missing resource table";
            return false;
        }

        const std::uint32_t recordCount = ReadU16(metadata.data(), 0);
        if (metadata.size() < 2U + (static_cast<std::size_t>(recordCount) * 8U))
        {
            error = "truncated resource table";
            return false;
        }
        std::vector<Record> records;
        if (!ParseRecords(stream, recordCount, records, error))
        {
            return false;
        }

        std::unordered_map<std::uint32_t, const ResourcePatch*> patchesByIndex;
        for (const ResourcePatch& patch : patches)
        {
            patchesByIndex[patch.index] = &patch;
        }

        std::vector<std::uint8_t> patched;
        patched.reserve(stream.size());
        std::vector<std::uint32_t> newLengths(records.size());
        for (std::size_t recordIndex = 0; recordIndex < records.size(); ++recordIndex)
        {
            const Record& record = records[recordIndex];
            const auto patch = patchesByIndex.find(record.index);
            if (patch == patchesByIndex.end())
            {
                patched.insert(patched.end(),
                               stream.begin() + static_cast<std::ptrdiff_t>(record.start),
                               stream.begin() + static_cast<std::ptrdiff_t>(record.end));
                newLengths[recordIndex] = static_cast<std::uint32_t>(record.end - record.start);
                continue;
            }

            std::vector<std::uint8_t> resource;
            if (!ReadResourceFile(patch->second->path, resource, error))
            {
                return false;
            }
            std::uint32_t headerSize = 0;
            if (!ParseModHeaderSize(resource, headerSize, error))
            {
                return false;
            }
            if (resource.size() > std::numeric_limits<std::uint32_t>::max())
            {
                error = "replacement resource is too large";
                return false;
            }
            const auto dataSize = static_cast<std::uint32_t>(resource.size() - headerSize);

            AppendU32(patched, record.type);
            AppendU32(patched, dataSize);
            patched.insert(patched.end(),
                           stream.begin() + static_cast<std::ptrdiff_t>(record.nameStart),
                           stream.begin() + static_cast<std::ptrdiff_t>(record.headerStart));
            patched.insert(patched.end(), resource.begin(), resource.end());
            newLengths[recordIndex] = static_cast<std::uint32_t>(8U + (record.headerStart - record.nameStart) + resource.size());
        }

        std::vector<std::uint8_t> newMetadata;
        AppendU16(newMetadata, static_cast<std::uint16_t>(recordCount));
        for (std::uint32_t entry = 0; entry < recordCount; ++entry)
        {
            if (entry >= newLengths.size())
            {
                error = "resource table does not match resource stream";
                return false;
            }
            const std::uint32_t id = ReadU32(metadata.data(), 2U + (static_cast<std::size_t>(entry) * 8U));
            AppendU32(newMetadata, id);
            AppendU32(newMetadata, newLengths[entry]);
        }
        const std::size_t extraMetadataOffset = 2U + (static_cast<std::size_t>(recordCount) * 8U);
        if (extraMetadataOffset < metadata.size())
        {
            newMetadata.insert(newMetadata.end(), metadata.begin() + static_cast<std::ptrdiff_t>(extraMetadataOffset), metadata.end());
        }

        std::vector<std::uint8_t> firstBlock;
        if (!BuildCompressedBlock(newMetadata, firstInfo, firstBlock, error))
        {
            return false;
        }
        std::vector<std::uint8_t> secondBlock;
        if (!BuildCompressedBlock(patched, secondInfo, secondBlock, error))
        {
            return false;
        }

        const std::size_t trailingOffset = secondEnd;
        if (firstBlock.size() + secondBlock.size() + (source.size() - trailingOffset) > std::numeric_limits<std::uint32_t>::max())
        {
            error = "patched .data container is too large";
            return false;
        }

        output.clear();
        output.reserve(firstBlock.size() + secondBlock.size() + (source.size() - trailingOffset));
        output.insert(output.end(), firstBlock.begin(), firstBlock.end());
        output.insert(output.end(), secondBlock.begin(), secondBlock.end());
        if (trailingOffset < source.size())
        {
            output.insert(output.end(), source.begin() + static_cast<std::ptrdiff_t>(trailingOffset), source.end());
        }
        return true;
    }
} // namespace AltairFix::Game::ForgeDataFile
