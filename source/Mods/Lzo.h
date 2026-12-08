#ifndef ALTAIRFIX_MODS_LZO_H
#define ALTAIRFIX_MODS_LZO_H

#include <cstddef>
#include <cstdint>

namespace AltairFix::Game::Lzo
{
    /// @brief Decompresses one LZO1X block.
    ///
    /// This is the decompressor used by AC1 `.data` containers. It performs
    /// bounds checks against both the input and output buffers.
    ///
    /// @param source Compressed bytes.
    /// @param sourceSize Number of compressed bytes.
    /// @param destination Output buffer.
    /// @param destinationSize Capacity of @p destination.
    /// @param written Receives the number of output bytes.
    /// @return @c true when the block decompressed successfully.
    [[nodiscard]] bool Decompress(const std::uint8_t* source, std::size_t sourceSize, std::uint8_t* destination, std::size_t destinationSize,
                                  std::size_t& written);
} // namespace AltairFix::Game::Lzo

#endif // ALTAIRFIX_MODS_LZO_H
