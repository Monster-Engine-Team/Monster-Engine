#pragma once
/**
 * BlockTextureCache - pictures compressed into blocks (BlockTexture) once, kept in the DiskCache and
 * read from there ever after. The key is a hash of all the blocks are made from: the source files'
 * bytes, how they are used, the encoder's version. A source that changes gives another key.
 *
 * SE_TEXTURE_BC=0 turns it off: every texture goes to the graphics card uncompressed.
 */
#include <cstdint>
#include <glm.hpp>
#include <initializer_list>
#include <string>
#include <vector>

#include "engine/core/DiskCache.h"
#include "engine/renderer/BlockTexture.h"

namespace se {

// A compressed picture with its mip levels, finest first, ready for the graphics card.
struct BlockPicture {
    struct Level {
        const uint8_t* data = nullptr;  // into `blob` or `made`
        size_t         size = 0;
    };
    BlockFormat        format = BlockFormat::None;  // None: RGBA8, kept as it was (see BlockWish::floor)
    int                w = 0, h = 0, channels = 0;
    glm::vec4          note{0.0f};  // what its maker wants to know without the texels (a cut-out's coverage, a mean)
    std::vector<Level> levels;

    CacheBlob            blob;  // read from the cache, or
    std::vector<uint8_t> made;  // worked out now
};

// Whether textures are compressed: the switch, and a device that reads BC7. Asked first from the
// thread that owns the GL context; from any thread after that.
bool BlockTexturesOn();
// In place of the switch, for checks that need both in one run.
void SetBlockTextures(bool on);

// The build player records only the block pictures actually requested by its scenes.
void CookBlockTextures();
bool FinishBlockTextures();

// Whether a picture of this size is worth it and fits: sides multiples of 4, neither under 64.
bool BlockSized(int w, int h);

// GL's name of the format.
uint32_t GlBlockFormat(BlockFormat format);

// The key of a picture made from these files: false if one cannot be read. `use`: how it is made
// from them (each way its own word), `options`: the numbers it depends on.
bool BlockPictureKey(std::initializer_list<std::string> files, const std::string& use, std::initializer_list<float> options, uint64_t& key);

// From the cache; false when it is not there, damaged or of another shape.
bool ReadBlockPicture(uint64_t key, BlockPicture& out);

// Under this the blocks are too far from the picture (dB): 35 is 4.5 of 255 off, about 2 degrees of a normal.
// The best effort of the encoder adds 0.1 dB to such pictures: noise as fine as a texel fits no block.
constexpr double kBlockPsnrFloor = 35.0;

struct BlockWish {
    BlockFormat format   = BlockFormat::Bc7;  // None: kept as they are, for the cache alone
    int         channels = 4;
    glm::vec4   note{0.0f};
    double      floor = 0.0;  // dB: a finest level that comes out under it leaves the picture uncompressed; 0: never
    BlockEffort effort = BlockEffort::Quick;
};

// Compresses the levels (RGBA8, bottom row first, finest first) and keeps them in the cache.
BlockPicture MakeBlockPicture(uint64_t key, const std::vector<std::vector<uint8_t>>& levels, int w, int h, const BlockWish& wish);

}  // namespace se
