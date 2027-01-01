#include "engine/renderer/BlockTextureCache.h"

#include <glad/glad.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <unordered_set>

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

// A level's bytes: as blocks, or as RGBA8 where the picture was kept as it is (BlockFormat::None).
size_t LevelBytes(BlockFormat format, int w, int h) { return format == BlockFormat::None ? static_cast<size_t>(w) * h * 4 : BlockBytes(format, w, h); }

// What the blocks give back against the texels, in dB over the picture's channels that the format has.
double BlockPsnr(const BlockWish& wish, const std::vector<uint8_t>& blocks, const std::vector<uint8_t>& rgba, int w, int h) {
    const int            channels = wish.format == BlockFormat::Bc4 ? 1 : wish.format == BlockFormat::Bc5 ? 2 : std::clamp(wish.channels, 1, 4);
    std::vector<uint8_t> back;
    DecodeBlocks(wish.format, blocks.data(), w, h, back);
    uint64_t sum = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
        for (int c = 0; c < channels; ++c) {
            const int off = static_cast<int>(rgba[i + c]) - back[i + c];
            sum += static_cast<uint64_t>(off * off);
        }
    if (sum == 0) return 99.0;
    const double mean = static_cast<double>(sum) / (static_cast<double>(rgba.size() / 4) * channels);
    return 10.0 * std::log10(255.0 * 255.0 / mean);
}

// The levels as they lie one after another from `at`; false if `size` is not theirs to the byte.
bool PlaceLevels(BlockPicture& picture, int levels, const uint8_t* at, size_t size) {
    picture.levels.clear();
    for (int l = 0; l < levels; ++l) {
        const size_t bytes = LevelBytes(picture.format, LevelSide(picture.w, l), LevelSide(picture.h, l));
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

namespace {
namespace fs = std::filesystem;
constexpr const char* kCooked = "assets/cooked/texbc";
struct CookedPictures {
    std::mutex lock;
    std::unordered_set<uint64_t> used;
    bool active = false;
};
CookedPictures& Cook() {
    static CookedPictures state;
    return state;
}
void Requested(uint64_t key) {
    auto& cook = Cook();
    if (!cook.active) return;
    std::lock_guard guard(cook.lock);
    cook.used.insert(key);
}
}  // namespace

void CookBlockTextures() {
    Cook().active = true;
}

bool FinishBlockTextures() {
    auto& cook = Cook();
    std::lock_guard guard(cook.lock);
    std::error_code ec;
    fs::create_directories(kCooked, ec);
    if (ec || cook.used.empty()) return false;
    for (uint64_t key : cook.used) {
        const auto from = DiskCache::PathFor(kKind, kVersion, key);
        fs::copy_file(from, fs::path(kCooked) / from.filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) return false;
    }
    return true;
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
    CacheBlob blob;
    static const bool packaged = [] { std::error_code ec; return fs::is_directory(kCooked, ec); }();
    if (packaged && !Cook().active) {
        const auto file = fs::path(kCooked) / DiskCache::PathFor(kKind, kVersion, key).filename();
        blob = DiskCache::OpenFile(file, kKind, kVersion, key);
    }
    if (!blob) blob = DiskCache::Open(kKind, kVersion, key);
    if (!blob) return false;
    BlobReader  in(blob.Data(), blob.Size());
    EntryHeader e;
    if (!in.Pod(e) || e.format > BlockFormat::Bc7 || e.w < 1 || e.h < 1 || e.levels != LevelCount(e.w, e.h)) return false;
    BlockPicture picture;
    picture.format = e.format, picture.w = e.w, picture.h = e.h, picture.channels = e.channels, picture.note = e.note;
    if (!PlaceLevels(picture, e.levels, blob.Data() + sizeof e, blob.Size() - sizeof e)) return false;
    DiskCache::Tally(blob.Data(), blob.Size());
    picture.blob = std::move(blob);
    Requested(key);
    out          = std::move(picture);
    return true;
}

BlockPicture MakeBlockPicture(uint64_t key, const std::vector<std::vector<uint8_t>>& levels, int w, int h, const BlockWish& wish) {
    SE_LOAD_SCOPE("texture: compress (first time)");
    std::vector<std::vector<uint8_t>> blocks;
    if (wish.format != BlockFormat::None) blocks.push_back(EncodeBlocks(wish.format, levels[0].data(), w, h, wish.effort));
    const bool  exact = blocks.empty() || (wish.floor > 0.0 && BlockPsnr(wish, blocks[0], levels[0], w, h) < wish.floor);
    EntryHeader e;
    e.format = exact ? BlockFormat::None : wish.format;
    e.w = w, e.h = h, e.channels = wish.channels, e.levels = static_cast<int32_t>(levels.size()), e.note = wish.note;
    for (int l = 1; l < e.levels && !exact; ++l) blocks.push_back(EncodeBlocks(wish.format, levels[l].data(), LevelSide(w, l), LevelSide(h, l), wish.effort));
    BlobWriter entry;
    entry.Pod(e);
    for (const std::vector<uint8_t>& level : exact ? levels : blocks) entry.Bytes(level.data(), level.size());
    DiskCache::Tally(entry.bytes.data(), entry.bytes.size());
    DiskCache::Write(kKind, kVersion, key, entry.bytes.data(), entry.bytes.size());
    Requested(key);
    BlockPicture picture;
    picture.format = e.format, picture.w = w, picture.h = h, picture.channels = wish.channels, picture.note = wish.note;
    picture.made = std::move(entry.bytes);
    PlaceLevels(picture, e.levels, picture.made.data() + sizeof e, picture.made.size() - sizeof e);
    return picture;
}

}  // namespace se
