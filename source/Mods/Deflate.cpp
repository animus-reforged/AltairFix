#include "Mods/Deflate.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace AltairFix::Game::Deflate
{
    namespace
    {
        constexpr std::size_t MAX_OUTPUT_SIZE = 256U * 1024U * 1024U;

        /// @brief Reads bits from a DEFLATE stream, least significant bit first.
        class BitReader
        {
        public:
            BitReader(const std::uint8_t* data, std::size_t size) : m_data(data), m_size(size) {}

            [[nodiscard]] bool Valid() const
            {
                return m_valid;
            }

            [[nodiscard]] std::uint32_t Bits(std::uint32_t count)
            {
                if (!m_valid || count > 16U)
                {
                    m_valid = false;
                    return 0;
                }

                while (m_bitCount < count)
                {
                    if (m_byteIndex >= m_size)
                    {
                        m_valid = false;
                        return 0;
                    }
                    m_bitBuffer |= static_cast<std::uint32_t>(m_data[m_byteIndex++]) << m_bitCount;
                    m_bitCount += 8;
                }

                const std::uint32_t result = m_bitBuffer & ((1U << count) - 1U);
                m_bitBuffer >>= count;
                m_bitCount -= count;
                return result;
            }

            void AlignToByte()
            {
                m_bitBuffer = 0;
                m_bitCount = 0;
            }

            [[nodiscard]] const std::uint8_t* CurrentData() const
            {
                return m_data + m_byteIndex;
            }

            [[nodiscard]] std::size_t Remaining() const
            {
                return m_size - m_byteIndex;
            }

            void Skip(std::size_t count)
            {
                if (count > Remaining())
                {
                    m_valid = false;
                    return;
                }
                m_byteIndex += count;
            }

        private:
            const std::uint8_t* m_data = nullptr;
            std::size_t m_size = 0;
            std::size_t m_byteIndex = 0;
            std::uint32_t m_bitBuffer = 0;
            std::uint32_t m_bitCount = 0;
            bool m_valid = true;
        };

        /// @brief Canonical Huffman decoder built from code lengths.
        class Huffman
        {
        public:
            [[nodiscard]] bool Build(const std::uint8_t* lengths, std::size_t count)
            {
                m_count.fill(0);
                m_symbols.clear();

                for (std::size_t i = 0; i < count; ++i)
                {
                    if (lengths[i] > 15)
                    {
                        return false;
                    }
                    if (lengths[i] > 0)
                    {
                        ++m_count[lengths[i]];
                    }
                }

                std::uint32_t code = 0;
                std::uint32_t used = 0;
                for (std::size_t length = 1; length <= 15; ++length)
                {
                    code = (code + m_count[length - 1U]) << 1U;
                    m_firstCode[length] = code;
                    m_firstSymbol[length] = used;
                    used += m_count[length];
                    if (code + m_count[length] > (1U << length))
                    {
                        return false;
                    }
                }

                m_symbols.reserve(used);
                for (std::size_t length = 1; length <= 15; ++length)
                {
                    for (std::size_t symbol = 0; symbol < count; ++symbol)
                    {
                        if (lengths[symbol] == length)
                        {
                            m_symbols.push_back(static_cast<int>(symbol));
                        }
                    }
                }
                return true;
            }

            [[nodiscard]] int Decode(BitReader& reader) const
            {
                std::uint32_t code = 0;
                for (std::size_t length = 1; length <= 15; ++length)
                {
                    code = (code << 1U) | reader.Bits(1);
                    const std::uint32_t index = code - m_firstCode[length];
                    if (index < m_count[length] && static_cast<std::size_t>(m_firstSymbol[length] + index) < m_symbols.size())
                    {
                        return m_symbols[static_cast<std::size_t>(m_firstSymbol[length] + index)];
                    }
                }
                return -1;
            }

            [[nodiscard]] bool HasCodes() const
            {
                return !m_symbols.empty();
            }

        private:
            std::array<std::uint32_t, 16> m_count{};
            std::array<std::uint32_t, 16> m_firstCode{};
            std::array<std::uint32_t, 16> m_firstSymbol{};
            std::vector<int> m_symbols;
        };

        constexpr std::array<int, 29> LENGTH_BASE = {
            3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
        };
        constexpr std::array<int, 29> LENGTH_EXTRA = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        constexpr std::array<int, 30> DISTANCE_BASE = {
            1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
        };
        constexpr std::array<int, 30> DISTANCE_EXTRA = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        constexpr std::array<int, 19> CODE_LENGTH_ORDER = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

        /// @brief Copies a back-reference, optionally repeating an overlapping pattern.
        void CopyBackReference(std::vector<std::uint8_t>& output, std::size_t distance, std::size_t length)
        {
            if (distance == 0 || distance > output.size())
            {
                return;
            }
            const std::size_t start = output.size() - distance;
            for (std::size_t i = 0; i < length; ++i)
            {
                output.push_back(output[start + (i % distance)]);
            }
        }

        [[nodiscard]] bool BuildFixedTrees(Huffman& literal, Huffman& distance)
        {
            std::array<std::uint8_t, 288> literalLengths{};
            for (std::size_t i = 0; i <= 143; ++i)
            {
                literalLengths[i] = 8;
            }
            for (std::size_t i = 144; i <= 255; ++i)
            {
                literalLengths[i] = 9;
            }
            for (std::size_t i = 256; i <= 279; ++i)
            {
                literalLengths[i] = 7;
            }
            for (std::size_t i = 280; i <= 287; ++i)
            {
                literalLengths[i] = 8;
            }

            std::array<std::uint8_t, 30> distanceLengths{};
            distanceLengths.fill(5);

            return literal.Build(literalLengths.data(), literalLengths.size()) && distance.Build(distanceLengths.data(), distanceLengths.size());
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - dynamic header parser
        [[nodiscard]] bool BuildDynamicTrees(BitReader& reader, Huffman& literal, Huffman& distance)
        {
            const int literalCount = static_cast<int>(reader.Bits(5)) + 257;
            const int distanceCount = static_cast<int>(reader.Bits(5)) + 1;
            const int codeLengthCount = static_cast<int>(reader.Bits(4)) + 4;
            if (!reader.Valid() || literalCount > 286 || distanceCount > 30)
            {
                return false;
            }

            std::array<std::uint8_t, 19> codeLengths{};
            for (int i = 0; i < codeLengthCount; ++i)
            {
                codeLengths[static_cast<std::size_t>(CODE_LENGTH_ORDER[static_cast<std::size_t>(i)])] = static_cast<std::uint8_t>(reader.Bits(3));
            }
            if (!reader.Valid())
            {
                return false;
            }

            Huffman codeTree;
            if (!codeTree.Build(codeLengths.data(), codeLengths.size()))
            {
                return false;
            }

            std::array<std::uint8_t, 320> lengths{};
            std::size_t index = 0;
            const std::size_t total = static_cast<std::size_t>(literalCount) + static_cast<std::size_t>(distanceCount);
            while (index < total)
            {
                const int symbol = codeTree.Decode(reader);
                if (!reader.Valid())
                {
                    return false;
                }
                if (symbol >= 0 && symbol <= 15)
                {
                    lengths[index++] = static_cast<std::uint8_t>(symbol);
                }
                else if (symbol == 16)
                {
                    if (index == 0)
                    {
                        return false;
                    }
                    const std::uint8_t previous = lengths[index - 1];
                    const int repeat = 3 + static_cast<int>(reader.Bits(2));
                    if (index + static_cast<std::size_t>(repeat) > lengths.size())
                    {
                        return false;
                    }
                    std::fill_n(lengths.begin() + static_cast<std::ptrdiff_t>(index), static_cast<std::size_t>(repeat), previous);
                    index += static_cast<std::size_t>(repeat);
                }
                else if (symbol == 17)
                {
                    const int repeat = 3 + static_cast<int>(reader.Bits(3));
                    if (index + static_cast<std::size_t>(repeat) > lengths.size())
                    {
                        return false;
                    }
                    std::fill_n(lengths.begin() + static_cast<std::ptrdiff_t>(index), static_cast<std::size_t>(repeat), 0);
                    index += static_cast<std::size_t>(repeat);
                }
                else if (symbol == 18)
                {
                    const int repeat = 11 + static_cast<int>(reader.Bits(7));
                    if (index + static_cast<std::size_t>(repeat) > lengths.size())
                    {
                        return false;
                    }
                    std::fill_n(lengths.begin() + static_cast<std::ptrdiff_t>(index), static_cast<std::size_t>(repeat), 0);
                    index += static_cast<std::size_t>(repeat);
                }
                else
                {
                    return false;
                }
            }

            return literal.Build(lengths.data(), static_cast<std::size_t>(literalCount)) &&
                   distance.Build(lengths.data() + literalCount, static_cast<std::size_t>(distanceCount));
        }

        [[nodiscard]] bool DecodeCompressedBlock(BitReader& reader, const Huffman& literal, const Huffman& distance, std::vector<std::uint8_t>& output)
        {
            while (reader.Valid())
            {
                const int symbol = literal.Decode(reader);
                if (symbol < 0 || !reader.Valid())
                {
                    return false;
                }
                if (symbol < 256)
                {
                    if (output.size() >= MAX_OUTPUT_SIZE)
                    {
                        return false;
                    }
                    output.push_back(static_cast<std::uint8_t>(symbol));
                    continue;
                }
                if (symbol == 256)
                {
                    return true;
                }
                if (symbol > 285)
                {
                    return false;
                }

                const auto lengthIndex = static_cast<std::size_t>(symbol - 257);
                const std::size_t length = static_cast<std::size_t>(LENGTH_BASE[lengthIndex]) + reader.Bits(LENGTH_EXTRA[lengthIndex]);
                const int distanceSymbol = distance.Decode(reader);
                if (distanceSymbol < 0 || distanceSymbol >= 30 || !reader.Valid())
                {
                    return false;
                }
                const auto distanceIndex = static_cast<std::size_t>(distanceSymbol);
                const std::size_t distance = static_cast<std::size_t>(DISTANCE_BASE[distanceIndex]) + reader.Bits(DISTANCE_EXTRA[distanceIndex]);
                if (!reader.Valid() || length > MAX_OUTPUT_SIZE - output.size())
                {
                    return false;
                }
                CopyBackReference(output, distance, length);
            }
            return false;
        }
    } // namespace

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - sequential block loop
    bool Inflate(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& output)
    {
        if (data == nullptr || size == 0)
        {
            return false;
        }

        BitReader reader(data, size);
        output.clear();
        output.reserve(64U * 1024U);

        bool final = false;
        while (!final && reader.Valid())
        {
            final = reader.Bits(1) != 0;
            const std::uint32_t type = reader.Bits(2);
            if (!reader.Valid())
            {
                return false;
            }

            if (type == 0)
            {
                reader.AlignToByte();
                const std::uint32_t length = reader.Bits(16);
                const std::uint32_t inverse = reader.Bits(16);
                if (!reader.Valid() || (length ^ 0xFFFFU) != inverse)
                {
                    return false;
                }
                if (length > reader.Remaining() || length > MAX_OUTPUT_SIZE - output.size())
                {
                    return false;
                }
                const std::uint8_t* const bytes = reader.CurrentData();
                output.insert(output.end(), bytes, bytes + length);
                reader.Skip(length);
            }
            else if (type == 1 || type == 2)
            {
                Huffman literal;
                Huffman distance;
                const bool treesReady = type == 1 ? BuildFixedTrees(literal, distance) : BuildDynamicTrees(reader, literal, distance);
                if (!treesReady || !DecodeCompressedBlock(reader, literal, distance, output))
                {
                    return false;
                }
            }
            else
            {
                return false;
            }
        }

        return reader.Valid() && final;
    }
} // namespace AltairFix::Game::Deflate
