#pragma once
/**
 * BlockTexture - RGBA8 pictures turned into the graphics card's 4 x 4 texel blocks on the CPU, and back.
 *
 *   Bc4  one channel (red), 8 bytes a block   (half of R8)
 *   Bc5  two channels (red, green), 16 bytes  (half of RG8)
 *   Bc7  colour with or without alpha, 16     (a quarter of RGBA8)
 *
 * Blocks cannot be turned over once made: a picture is given bottom row first, as GL reads it. A side
 * that is not a multiple of 4 (the small mip levels) is padded by repeating its last row and column.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

namespace se {

enum class BlockFormat : uint32_t { None = 0, Bc4 = 4, Bc5 = 5, Bc7 = 7 };

// Part of every cache key: raised when the same picture would give other blocks.
constexpr uint32_t kBlockEncoderVersion = 1;

// Bytes the format takes for a w x h picture.
size_t BlockBytes(BlockFormat format, int w, int h);

// `rgba`: w x h texels, 4 bytes each, rows packed. Safe from any number of threads.
std::vector<uint8_t> EncodeBlocks(BlockFormat format, const uint8_t* rgba, int w, int h);

// The texels the blocks give back, as a shader reads them (Bc4: red, 0, 0, 255). False: a block that
// is not valid (its texels black).
bool DecodeBlocks(BlockFormat format, const uint8_t* blocks, int w, int h, std::vector<uint8_t>& rgba);

// A picture (moved in as level 0) and its mip levels down to 1 x 1, each made from the one above as
// glGenerateMipmap makes them: the linear filter at each texel's middle, the 2 x 2 mean for an even side.
std::vector<std::vector<uint8_t>> MipLevels(std::vector<uint8_t> rgba, int w, int h);

}  // namespace se
