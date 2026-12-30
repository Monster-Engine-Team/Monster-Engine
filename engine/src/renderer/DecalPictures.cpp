#include "engine/renderer/DecalPictures.h"

#include <glad/glad.h>
#include <stb_image.h>

#include <algorithm>
#include <cstring>
#include <future>
#include <memory>
#include <vector>

#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/BlockTextureCache.h"

namespace se {

namespace {

constexpr float kVersion = 1.0f;  // raised when a square would give other blocks: part of their cache keys

struct Sheets {
    std::string colour, normal;
    int         columns = 0, rows = 0;
    bool        blocks = false;  // if their size allows it

    int Layers() const { return 2 * columns * rows; }
};

struct Pixels {
    std::unique_ptr<uint8_t, void (*)(void*)> rgba{nullptr, stbi_image_free};
    int                                       w = 0, h = 0;
};

Pixels Decode(const std::string& path) {
    Pixels p;
    int    n = 0;
    stbi_set_flip_vertically_on_load(true);  // (as every other reader here: the lowest row first)
    p.rgba.reset(stbi_load(path.c_str(), &p.w, &p.h, &n, 4));
    return p;
}

// Layer `layer`'s square of its sheet, its rows from the bottom.
std::vector<uint8_t> Square(const Pixels& sheet, const Sheets& from, int layer, int size) {
    const int            k = layer / 2, left = (k % from.columns) * size, low = (from.rows - 1 - k / from.columns) * size;
    const size_t         line = static_cast<size_t>(size) * 4u;
    std::vector<uint8_t> square(line * static_cast<size_t>(size));
    for (int y = 0; y < size; ++y)
        std::memcpy(square.data() + line * static_cast<size_t>(y), sheet.rgba.get() + (static_cast<size_t>(low + y) * sheet.w + left) * 4u, line);
    return square;
}

bool LayerKey(const Sheets& from, int layer, uint64_t& key) {
    return BlockPictureKey({from.colour, from.normal}, from.blocks ? "decal picture" : "decal picture exact",
                           {kVersion, static_cast<float>(layer), static_cast<float>(from.columns), static_cast<float>(from.rows)}, key);
}

// All the layers from the cache; none if one is not there.
std::vector<BlockPicture> Cached(const Sheets& from) {
    std::vector<BlockPicture> layers(static_cast<size_t>(from.Layers()));
    for (int l = 0; l < from.Layers(); ++l) {
        uint64_t key = 0;
        if (!LayerKey(from, l, key) || !ReadBlockPicture(key, layers[static_cast<size_t>(l)])) return {};
        if (layers[static_cast<size_t>(l)].w != layers[0].w) return {};
    }
    return layers;
}

// All the layers from the sheets, a job each.
std::vector<BlockPicture> Made(const Sheets& from) {
    const Pixels colour = Decode(from.colour), normal = Decode(from.normal);
    const int    size = colour.w / from.columns;
    if (!colour.rgba || !normal.rgba || colour.w != normal.w || colour.h != normal.h || size <= 0 || size * from.columns != colour.w || size * from.rows != colour.h) return {};
    const BlockFormat                      format = from.blocks && BlockSized(size, size) ? BlockFormat::Bc7 : BlockFormat::None;
    std::vector<std::future<BlockPicture>> jobs;
    for (int l = 0; l < from.Layers(); ++l)
        jobs.push_back(LoadJobs().Submit([&, l] {
            uint64_t key = 0;
            LayerKey(from, l, key);
            const auto levels = MipLevels(Square(l % 2 ? normal : colour, from, l, size), size, size);
            return MakeBlockPicture(key, levels, size, size, {.format = format});
        }));
    std::vector<BlockPicture> layers;
    for (auto& job : jobs) layers.push_back(job.get());
    return layers;
}

void Upload(const std::vector<BlockPicture>& layers) {
    const BlockPicture& first  = layers.front();
    const bool          blocks = first.format != BlockFormat::None;
    const GLenum        format = blocks ? GlBlockFormat(first.format) : GL_RGBA8;
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLsizei>(first.levels.size()), format, first.w, first.h, static_cast<GLsizei>(layers.size()));
    for (GLint s = 0; s < static_cast<GLint>(layers.size()); ++s) {
        const std::vector<BlockPicture::Level>& levels = layers[static_cast<size_t>(s)].levels;
        for (GLint l = 0; l < static_cast<GLint>(levels.size()); ++l) {
            const GLsizei side = std::max(first.w >> l, 1);
            if (blocks) glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, s, side, side, 1, format, static_cast<GLsizei>(levels[l].size), levels[l].data);
            else glTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, s, side, side, 1, GL_RGBA, GL_UNSIGNED_BYTE, levels[l].data);
        }
    }
}

void SetSampling() {
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
}

}  // namespace

bool DecalPictures::Load(const std::string& colour, const std::string& normal, int columns, int rows) {
    SE_LOAD_SCOPE("decal pictures");
    Release();
    if (columns <= 0 || rows <= 0) return false;
    const Sheets              from{colour, normal, columns, rows, BlockTexturesOn()};
    std::vector<BlockPicture> layers = Cached(from);
    if (layers.empty()) layers = Made(from);
    if (layers.empty()) {
        SE_LOG_WARN("Decal pictures: {} and {} not read as {} x {} squares: marks are drawn from noise", colour, normal, columns, rows);
        return false;
    }
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &array_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, array_);
    Upload(layers);
    SetSampling();
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    count_ = columns * rows;
    SE_LOG_INFO("Decal pictures: {}, {} px each{}", count_, layers.front().w, layers.front().format == BlockFormat::None ? "" : ", in blocks");
    return true;
}

void DecalPictures::Release() {
    if (array_) glDeleteTextures(1, &array_);
    array_ = 0, count_ = 0;
}

}  // namespace se
