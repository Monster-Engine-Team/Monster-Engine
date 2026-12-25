#include "engine/renderer/BlockTextureCache.h"

#include <glad/glad.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>

#include "engine/core/LoadProfile.h"
#include "engine/gfx/VkGl.h"

namespace se {

namespace {

constexpr const char* kKind     = "texbc";
constexpr uint32_t    kVersion  = 1;   // the entry's layout
constexpr int         kSmallest = 64;  // texels a side: under this there is next to nothing to save

enum class Switch { NotAsked, Off, On };
std::atomic<Switch> g_switch{Switch::NotAsked};

bool DeviceReadsBc7() {
    // Core GL has BC7 since 4.2 whatever formats the driver lists; behind Vulkan the list tells.
    if (!vkgl::Active()) return GLAD_GL_VERSION_4_2 != 0;
    GLint count = 0;
    glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &count);
    if (count <= 0) return false;
    std::vector<GLint> formats(static_cast<size_t>(count));
    glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, formats.data());
    return std::find(formats.begin(), formats.end(), GL_COMPRESSED_RGBA_BPTC_UNORM) != formats.end();
}

struct EntryHeader {
    BlockFormat format = BlockFormat::None;
    int32_t     w = 0, h = 0, channels = 0, levels = 0;
    glm::vec4   note{0.0f};
};

int LevelSide(int side, int level) { return std::max(side >> level, 1); }

int LevelCount(int w, int h) {
    int levels = 1;
    while (LevelSide(std::max(w, h), levels - 1) > 1) ++levels;
    return levels;
}

// The levels as they lie one after another from `at`; false if `size` is not theirs to the byte.
bool PlaceLevels(BlockPicture& picture, int levels, const uint8_t* at, size_t size) {
    picture.levels.clear();
    for (int l = 0; l < levels; ++l) {
        const size_t bytes = BlockBytes(picture.format, LevelSide(picture.w, l), LevelSide(picture.h, l));
        if (bytes > size) return false;
        picture.levels.push_back({at, bytes});
        at += bytes, size -= bytes;
    }
    return size == 0;
}

}  // namespace

bool BlockTexturesOn() {
    if (g_switch == Switch::NotAsked) {
        const char* v   = std::getenv("SE_TEXTURE_BC");
        const bool  off = v && v[0] == '0';
        g_switch        = !off && DeviceReadsBc7() ? Switch::On : Switch::Off;
    }
    return g_switch == Switch::On;
}

void SetBlockTextures(bool on) { g_switch = on && DeviceReadsBc7() ? Switch::On : Switch::Off; }

bool BlockSized(int w, int h) { return w >= kSmallest && h >= kSmallest && w % 4 == 0 && h % 4 == 0; }

uint32_t GlBlockFormat(BlockFormat format) {
    switch (format) {
        case BlockFormat::Bc4: return GL_COMPRESSED_RED_RGTC1;
        case BlockFormat::Bc5: return GL_COMPRESSED_RG_RGTC2;
        case BlockFormat::Bc7: return GL_COMPRESSED_RGBA_BPTC_UNORM;
        case BlockFormat::None: break;
    }
    return 0;
}

bool BlockPictureKey(std::initializer_list<std::string> files, const std::string& use, std::initializer_list<float> options, uint64_t& key) {
    SE_LOAD_SCOPE("texture: hash sources");
    Hasher h;
    h.Pod(kBlockEncoderVersion).Str(use);
    for (float o : options) h.Pod(o);
    for (const std::string& file : files) {
        uint64_t bytes = 0;
        if (!DiskCache::FileHash(file, bytes)) return false;
        h.Pod(bytes);
    }
    key = h.Value();
    return true;
}

bool ReadBlockPicture(uint64_t key, BlockPicture& out) {
    SE_LOAD_SCOPE("texture: read blocks");
    CacheBlob blob = DiskCache::Open(kKind, kVersion, key);
    if (!blob) return false;
    BlobReader  in(blob.Data(), blob.Size());
    EntryHeader e;
    if (!in.Pod(e) || !GlBlockFormat(e.format) || e.w < 1 || e.h < 1 || e.levels != LevelCount(e.w, e.h)) return false;
    BlockPicture picture;
    picture.format = e.format, picture.w = e.w, picture.h = e.h, picture.channels = e.channels, picture.note = e.note;
    if (!PlaceLevels(picture, e.levels, blob.Data() + sizeof e, blob.Size() - sizeof e)) return false;
    DiskCache::Tally(blob.Data(), blob.Size());
    picture.blob = std::move(blob);
    out          = std::move(picture);
    return true;
}

BlockPicture MakeBlockPicture(uint64_t key, BlockFormat format, const std::vector<std::vector<uint8_t>>& levels, int w, int h, int channels,
                              const glm::vec4& note) {
    SE_LOAD_SCOPE("texture: compress (first time)");
    EntryHeader e;
    e.format = format, e.w = w, e.h = h, e.channels = channels, e.levels = static_cast<int32_t>(levels.size()), e.note = note;
    BlobWriter entry;
    entry.Pod(e);
    for (size_t l = 0; l < levels.size(); ++l) {
        const std::vector<uint8_t> blocks = EncodeBlocks(format, levels[l].data(), LevelSide(w, static_cast<int>(l)), LevelSide(h, static_cast<int>(l)));
        entry.Bytes(blocks.data(), blocks.size());
    }
    DiskCache::Tally(entry.bytes.data(), entry.bytes.size());
    DiskCache::Write(kKind, kVersion, key, entry.bytes.data(), entry.bytes.size());
    BlockPicture picture;
    picture.format = format, picture.w = w, picture.h = h, picture.channels = channels, picture.note = note;
    picture.made = std::move(entry.bytes);
    PlaceLevels(picture, e.levels, picture.made.data() + sizeof e, picture.made.size() - sizeof e);
    return picture;
}

}  // namespace se
