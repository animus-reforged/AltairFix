#ifndef ALTAIRFIX_GAME_DEFLATE_H
#define ALTAIRFIX_GAME_DEFLATE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace AltairFix::Game::Deflate
{
    /// @brief Decompresses a raw DEFLATE stream (RFC 1951).
    ///
    /// Used to read the compressed entries inside uMod/TPF ZIP packages without
    /// adding a zlib dependency to the ASI. Stored, fixed-Huffman and
    /// dynamic-Huffman blocks are supported.
    ///
    /// @param data Pointer to the raw DEFLATE payload.
    /// @param size Number of bytes available at @p data.
    /// @param output Receives the decompressed bytes.
    /// @return @c true when the stream was decoded completely.
    [[nodiscard]] bool Inflate(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& output);
} // namespace AltairFix::Game::Deflate

#endif // ALTAIRFIX_GAME_DEFLATE_H
