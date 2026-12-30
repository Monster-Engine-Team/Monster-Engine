#include "engine/renderer/Texture.h"

#include <glad/glad.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "DdsPicture.h"
#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/BlockTextureCache.h"
#include "engine/renderer/TextureStreaming.h"
#include <stb_image.h>

namespace se {

namespace {

bool AsyncLoads() {
    static const bool on = [] {
        const char* v = std::getenv("SE_TEXTURE_ASYNC");
        return !(v && v[0] == '0');
    }();
    return on;
}

// The textures waiting to be sent to the GPU (FinishLoads goes through them).
std::mutex                 g_pendingLock;
std::set<const Texture*>   g_pending;

void Register(const Texture* t) {
    std::lock_guard<std::mutex> g(g_pendingLock);
    g_pending.insert(t);
}
void Unregister(const Texture* t) {
    std::lock_guard<std::mutex> g(g_pendingLock);
    g_pending.erase(t);
}

// stb_image's vertical flip, for the thread doing the decoding: on a worker its own flag (the
// global one is the main thread's, and other loaders change it), on the caller's thread the
// global one as every loader of the engine sets it.
void FlipRowsOnLoad(bool onWorker) {
    if (onWorker) stbi_set_flip_vertically_on_load_thread(1);
    else stbi_set_flip_vertically_on_load(true);
}

void Formats(int channels, GLenum& internalFormat, GLenum& dataFormat) {
    switch (channels) {
        case 4: internalFormat = GL_RGBA8, dataFormat = GL_RGBA; break;
        case 3: internalFormat = GL_RGB8, dataFormat = GL_RGB; break;
        case 2: internalFormat = GL_RG8, dataFormat = GL_RG; break;
        case 1: internalFormat = GL_R8, dataFormat = GL_RED; break;
        default: internalFormat = GL_RGB8, dataFormat = GL_RGB; break;
    }
}

void Anisotropy(GLenum target) {
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
}

// The value v such that `share` of the texels have alpha >= v (256 steps).
float AlphaQuantile(const std::vector<uint8_t>& rgba, float share) {
    std::vector<size_t> hist(256, 0);
    for (size_t i = 3; i < rgba.size(); i += 4) ++hist[rgba[i]];
    const size_t want = static_cast<size_t>(share * static_cast<float>(rgba.size() / 4) + 0.5f);
    size_t       seen = 0;
    for (int v = 255; v >= 0; --v) {
        seen += hist[static_cast<size_t>(v)];
        if (seen >= want) return std::max(static_cast<float>(v), 0.5f) / 255.0f;
    }
    return 1.0f / 255.0f;
}

// A cut-out's mip levels (see Texture::CreateCutout), finest first; `coverage`: the share of
// texels kept at full size.
std::vector<std::vector<uint8_t>> CutoutLevels(std::vector<uint8_t> level, int w, int h, float cutoff, float& coverage) {
    SE_LOAD_SCOPE("texture: cut-out mips (cpu)");
    // The colour of what is cut away: spread in from the kept texels round it, a ring at a time.
    {
        const uint8_t        edge = static_cast<uint8_t>(std::clamp(cutoff * 255.0f * 0.5f, 1.0f, 254.0f));
        std::vector<uint8_t> known(static_cast<size_t>(w) * h), next;
        for (size_t i = 0; i < known.size(); ++i) known[i] = level[i * 4 + 3] >= edge;
        for (int ring = 0; ring < 8; ++ring) {
            next = known;
            bool grew = false;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    if (known[i]) continue;
                    int sum[3] = {0, 0, 0}, count = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = x + dx, ny = y + dy;
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                            const size_t j = static_cast<size_t>(ny) * w + nx;
                            if (!known[j]) continue;
                            for (int k = 0; k < 3; ++k) sum[k] += level[j * 4 + k];
                            ++count;
                        }
                    if (count == 0) continue;
                    for (int k = 0; k < 3; ++k) level[i * 4 + k] = static_cast<uint8_t>(sum[k] / count);
                    next[i] = 1, grew = true;
                }
            known.swap(next);
            if (!grew) break;
        }
    }
    size_t        kept = 0;
    const uint8_t cut  = static_cast<uint8_t>(std::clamp(cutoff * 255.0f, 1.0f, 255.0f));
    for (size_t i = 3; i < level.size(); i += 4) kept += level[i] >= cut;
    coverage = static_cast<float>(kept) / static_cast<float>(level.size() / 4);

    std::vector<std::vector<uint8_t>> levels;
    int                               lw = w, lh = h;
    levels.push_back(std::move(level));
    while (lw > 1 || lh > 1) {
        const std::vector<uint8_t>& above = levels.back();
        const int                   nw = std::max(lw / 2, 1), nh = std::max(lh / 2, 1);
        std::vector<uint8_t>        down(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x) {
                float c[3] = {0, 0, 0}, a = 0.0f, wsum = 0.0f;
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx) {
                        const int    sx = std::min(x * 2 + dx, lw - 1), sy = std::min(y * 2 + dy, lh - 1);
                        const size_t j  = (static_cast<size_t>(sy) * lw + sx) * 4;
                        const float  wa = above[j + 3] / 255.0f + 1e-3f;  // (the colour weighted by what shows)
                        for (int k = 0; k < 3; ++k) c[k] += above[j + k] * wa;
                        wsum += wa;
                        a += above[j + 3];
                    }
                const size_t i = (static_cast<size_t>(y) * nw + x) * 4;
                for (int k = 0; k < 3; ++k) down[i + k] = static_cast<uint8_t>(std::clamp(c[k] / wsum, 0.0f, 255.0f));
                down[i + 3] = static_cast<uint8_t>(std::clamp(a * 0.25f, 0.0f, 255.0f));
            }
        // As much of it over the cut-off as at full size.
        if (coverage > 0.0f && coverage < 1.0f) {
            const float q     = AlphaQuantile(down, coverage);
            const float scale = std::clamp(cutoff / q, 0.25f, 8.0f);
            for (size_t i = 3; i < down.size(); i += 4) down[i] = static_cast<uint8_t>(std::clamp(down[i] * scale, 0.0f, 255.0f));
        }
        levels.push_back(std::move(down));
        lw = nw, lh = nh;
    }
    return levels;
}

std::vector<BlockPicture::Level> InPlace(const std::vector<std::vector<uint8_t>>& levels) {
    std::vector<BlockPicture::Level> views;
    for (const std::vector<uint8_t>& l : levels) views.push_back({l.data(), l.size()});
    return views;
}

// The levels of a cut-out into a new GL texture (bound to the current unit, then unbound).
uint32_t UploadLevels(const std::vector<BlockPicture::Level>& levels, int w, int h, bool repeat) {
    SE_LOAD_SCOPE("texture: gpu upload");
    uint32_t id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int lw = w, lh = h;
    for (size_t mip = 0; mip < levels.size(); ++mip) {
        glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(mip), GL_RGBA8, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, levels[mip].data);
        lw = std::max(lw / 2, 1), lh = std::max(lh / 2, 1);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.size()) - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Anisotropy(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

// A picture as decoded (rows bottom first) into a new GL texture with mip levels made by the GPU.
uint32_t UploadPlain(const uint8_t* data, int w, int h, int channels) {
    GLenum internalFormat = GL_RGB8, dataFormat = GL_RGB;
    Formats(channels, internalFormat, dataFormat);
    uint32_t id = 0;
    glGenTextures(1, &id);
    if (id == 0) return 0;
    glBindTexture(GL_TEXTURE_2D, id);
    {
        SE_LOAD_SCOPE("texture: gpu upload");
        GLint align = 4;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);  // (stb_image's rows are packed)
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, w, h, 0, dataFormat, GL_UNSIGNED_BYTE, data);
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    }
    {
        SE_LOAD_SCOPE("texture: mip generation");
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Anisotropy(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

uint32_t UploadCompressed(const std::vector<BlockPicture::Level>& levels, int w, int h, GLenum format) {
    uint32_t id = 0;
    glGenTextures(1, &id);
    if (id == 0) return 0;
    glBindTexture(GL_TEXTURE_2D, id);
    {
        SE_LOAD_SCOPE("texture: gpu upload");
        const GLsizei n = static_cast<GLsizei>(levels.size());
        glTexStorage2D(GL_TEXTURE_2D, n, format, w, h);
        for (GLsizei l = 0; l < n; ++l)
            glCompressedTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, std::max(w >> l, 1), std::max(h >> l, 1), format,
                                      static_cast<GLsizei>(levels[l].size), levels[l].data);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels.size() > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Anisotropy(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

// --- What the textures read from files take on the graphics card --------------------------------------

std::atomic<int64_t> g_bytes{0}, g_uncompressedBytes{0};
std::atomic<int>     g_textures{0}, g_compressed{0};

// Bytes of a picture with its mip levels, `texelBytes` a texel (RGB is kept as RGBA).
uint64_t MippedBytes(int w, int h, int channels) {
    const uint64_t texelBytes = channels == 3 ? 4 : static_cast<uint64_t>(std::clamp(channels, 1, 4));
    uint64_t       bytes      = 0;
    for (int l = 0; std::max(w, h) >> l > 0; ++l) bytes += texelBytes * std::max(w >> l, 1) * std::max(h >> l, 1);
    return bytes;
}

BlockFormat FormatOf(TextureUse use, int channels) {
    if (use == TextureUse::NormalXY || channels == 2) return BlockFormat::Bc5;
    return channels == 1 ? BlockFormat::Bc4 : BlockFormat::Bc7;
}

// stb_image's texels as RGBA, as GL reads them from a texture of so many channels.
std::vector<uint8_t> ToRgba(const uint8_t* px, int w, int h, int channels) {
    const size_t         texels = static_cast<size_t>(w) * h;
    std::vector<uint8_t> out(texels * 4);
    for (size_t i = 0; i < texels; ++i) {
        for (int c = 0; c < 4; ++c) out[i * 4 + c] = c < channels ? px[i * channels + c] : (c == 3 ? 255 : 0);
    }
    return out;
}

}  // namespace

// A picture being read on a worker: what the worker leaves for the GPU.
struct Texture::Pending {
    // Set by the worker when it is done. (Not the pool's own future: the job holds this, and the
    // pool's future holds the job until it is gone.)
    std::promise<void>       done;
    std::shared_future<void> job = done.get_future().share();
    bool                     ok  = false;
    // A plain picture: as decoded (the GPU makes its mip levels).
    std::unique_ptr<unsigned char, void (*)(void*)> raw{nullptr, stbi_image_free};
    int                                             w = 0, h = 0, channels = 0;
    // A cut-out: every level, RGBA. A .dds file: every level as its blocks (compressed: GL's format).
    GLenum                            compressed = 0;
    bool                              cutout   = false;
    float                             coverage = 0.0f;
    std::vector<std::vector<uint8_t>> levels;
    int                               lastLevel = -1;  // the coarsest one read (none said: all are)
    // A picture compressed here, or found in the cache of those.
    BlockPicture blocks;

    void DecodePlain(const std::string& path, bool onWorker) {
        SE_LOAD_SCOPE("texture: decode image");
        FlipRowsOnLoad(onWorker);
        unsigned char* d = stbi_load(path.c_str(), &w, &h, &channels, 0);
        raw.reset(d);
        ok = d != nullptr;
    }

    // The picture as blocks: from the cache, else decoded, its mip levels made and compressed.
    void ReadAsBlocks(const std::string& path, TextureUse use, bool onWorker) {
        uint64_t key = 0;
        if (!BlockPictureKey({path}, use == TextureUse::NormalXY ? "normal xy unit" : use == TextureUse::Fine ? "fine" : "plain", {}, key)) return;
        ok = ReadBlockPicture(key, blocks);
        if (!ok) {
            DecodePlain(path, onWorker);
            if (!ok) return;
            auto rgba = MipLevels(ToRgba(raw.get(), w, h, channels), w, h);
            raw.reset();
            if (use == TextureUse::NormalXY) MakeNormalsUnit(rgba);
            const BlockEffort effort = use == TextureUse::Fine ? BlockEffort::Best : BlockEffort::Quick;
            blocks = MakeBlockPicture(key, rgba, w, h, {.format = FormatOf(use, channels), .channels = channels, .floor = kBlockPsnrFloor, .effort = effort});
        }
        w = blocks.w, h = blocks.h, channels = blocks.channels;
    }

    // The picture with mip levels of its used texels alone: from the cache, else made (as blocks, or as they are).
    void ReadUsed(const std::string& path, const UsedTexels& used, bool light, bool asBlocks, bool onWorker) {
        uint64_t          key = 0;
        const std::string how = (light ? "used 2 light " : "used 2 ") + std::to_string(used.Key());
        ok = asBlocks && BlockPictureKey({path}, how, {}, key) && ReadBlockPicture(key, blocks);
        if (!ok) {
            DecodePlain(path, onWorker);
            if (!ok) return;
            levels = UsedMipLevels(ToRgba(raw.get(), w, h, channels), w, h, used, light);
            raw.reset();
            if (!asBlocks) return;
            blocks = MakeBlockPicture(key, levels, w, h, {.format = FormatOf(TextureUse::Colour, channels), .channels = channels, .floor = kBlockPsnrFloor});
            levels.clear();
        }
        w = blocks.w, h = blocks.h, channels = blocks.channels;
    }

    // A picture worked out in code: from the cache by its recipe, else made (as blocks, or as it is).
    void ReadMade(const MadePicture& what, bool asBlocks) {
        w = what.width, h = what.height, channels = what.channels;
        const uint64_t key = Hasher().Str("made").Pod(kBlockEncoderVersion).Str(what.recipe).Pod(w).Pod(h).Pod(channels).Pod(what.use).Value();
        ok = asBlocks && ReadBlockPicture(key, blocks) && blocks.w == w && blocks.h == h;
        if (ok) return;
        std::vector<uint8_t> rgba = what.rgba();
        ok = rgba.size() == static_cast<size_t>(w) * h * 4;
        if (!ok) return;
        levels = MipLevels(std::move(rgba), w, h);
        if (!asBlocks) return;
        if (what.use == TextureUse::NormalXY) MakeNormalsUnit(levels);
        blocks = MakeBlockPicture(key, levels, w, h, {.format = FormatOf(what.use, channels), .channels = channels, .floor = kBlockPsnrFloor});
        levels.clear();
    }

    // A BC7 file: its blocks turned bottom first by way of the texels (kept in the cache), or the texels
    // themselves where blocks are not used.
    void ReadBc7Dds(const std::string& path, const DdsInfo& d, bool asBlocks) {
        uint64_t key = 0;
        const std::vector<std::vector<uint8_t>> file = std::exchange(levels, {});
        w = d.width, h = d.height, channels = d.channels;
        ok = asBlocks && BlockPictureKey({path}, "dds bc7", {}, key) && ReadBlockPicture(key, blocks);
        if (ok) return;
        std::vector<std::vector<uint8_t>> rgba;
        ok = DecodeBc7Dds(d, file, rgba);
        if (!ok) SE_LOG_ERROR("Texture: '{}': a BC7 block that is not valid", path);
        else if (asBlocks) blocks = MakeBlockPicture(key, rgba, w, h, {.channels = channels});
        else levels = std::move(rgba);
    }

    void DecodeDds(const std::string& path, bool asBlocks) {
        SE_LOAD_SCOPE("texture: read dds");
        DdsInfo     d;
        std::string why;
        ok = ReadDds(path, d, levels, why);
        if (!ok) {
            SE_LOG_ERROR("Texture: '{}': {}", path, why);
            return;
        }
        if (d.kind == 7) return ReadBc7Dds(path, d, asBlocks);
        w = d.width, h = d.height, channels = d.channels, compressed = d.format;
    }

    void ReadCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff, bool asBlocks, bool onWorker) {
        uint64_t key = 0;
        if (!asBlocks || !BlockPictureKey({colourPath, alphaPath}, "cut-out", {cutoff}, key)) return DecodeCutout(colourPath, alphaPath, cutoff, onWorker);
        ok = ReadBlockPicture(key, blocks);
        if (!ok) {
            DecodeCutout(colourPath, alphaPath, cutoff, onWorker);
            if (!ok) return;
            blocks = MakeBlockPicture(key, levels, w, h, {.channels = channels, .note = glm::vec4(coverage, 0.0f, 0.0f, 0.0f), .floor = kBlockPsnrFloor});
            levels.clear();
        }
        w = blocks.w, h = blocks.h, channels = blocks.channels, coverage = blocks.note.x;
    }

    void DecodeCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff, bool onWorker) {
        cutout = true;
        int                  aw = 0, ah = 0, an = 0, n = 0;
        unsigned char *      colour = nullptr, *alpha = nullptr;
        {
            SE_LOAD_SCOPE("texture: decode image");
            FlipRowsOnLoad(onWorker);
            colour = stbi_load(colourPath.c_str(), &w, &h, &n, 4);
            alpha  = stbi_load(alphaPath.c_str(), &aw, &ah, &an, 1);
        }
        if (!colour || !alpha || w < 1 || h < 1) {
            if (colour) stbi_image_free(colour);
            if (alpha) stbi_image_free(alpha);
            return;
        }
        std::vector<uint8_t> level(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i  = (static_cast<size_t>(y) * w + x) * 4;
                const int    sx = std::min(x * aw / w, aw - 1), sy = std::min(y * ah / h, ah - 1);
                level[i] = colour[i], level[i + 1] = colour[i + 1], level[i + 2] = colour[i + 2];
                level[i + 3] = alpha[static_cast<size_t>(sy) * aw + sx];
            }
        stbi_image_free(colour);
        stbi_image_free(alpha);
        channels = 4;
        levels   = CutoutLevels(std::move(level), w, h, cutoff, coverage);
        ok       = true;
    }
};

Texture::Texture(const std::string& path, TextureUse use) {
    LoadFromFile(path, use);
}

Texture::~Texture() {
    Release();
}

Texture::Texture(Texture&& other) noexcept
    : pending_(std::move(other.pending_)),
      id_(other.id_),
      path_(std::move(other.path_)),
      width_(other.width_),
      height_(other.height_),
      channels_(other.channels_),
      xyOnly_(other.xyOnly_),
      streamed_(std::move(other.streamed_)),
      memory_(std::exchange(other.memory_, {})) {
    if (pending_) Unregister(&other), Register(this);
    other.id_ = 0;
    other.width_ = 0;
    other.height_ = 0;
    other.channels_ = 0;
}

Texture& Texture::operator=(Texture&& other) noexcept {
    if (this != &other) {
        Release();
        pending_ = std::move(other.pending_);
        if (pending_) Unregister(&other), Register(this);
        id_ = other.id_;
        path_ = std::move(other.path_);
        width_ = other.width_;
        height_ = other.height_;
        channels_ = other.channels_;
        xyOnly_ = other.xyOnly_;
        streamed_ = std::move(other.streamed_);
        memory_ = std::exchange(other.memory_, {});
        other.id_ = 0;
        other.width_ = 0;
        other.height_ = 0;
        other.channels_ = 0;
    }
    return *this;
}

std::shared_ptr<Texture> Texture::Create(const std::string& path, TextureUse use) {
    auto texture = std::make_shared<Texture>(path, use);
    if (!texture->IsValid()) {
        return nullptr;
    }
    return texture;
}

std::shared_ptr<Texture> Texture::CreateUsed(const std::string& path, std::shared_ptr<const UsedTexels> used, bool light) {
    if (!used || used->Empty() || IsDds(path)) return Create(path);
    auto texture   = std::make_shared<Texture>();
    texture->path_ = path;
    if (!stbi_info(path.c_str(), &texture->width_, &texture->height_, &texture->channels_)) {
        SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
        return nullptr;
    }
    const bool asBlocks = BlockTexturesOn() && BlockSized(texture->width_, texture->height_);
    auto       p        = std::make_shared<Pending>();
    p->lastLevel        = used->LastLevel(texture->width_, texture->height_);
    SE_LOG_INFO("Texture: '{}': mip levels of what the mesh uses, 0 to {}", path, p->lastLevel);
    texture->Start(p, asBlocks, [path, used, light, asBlocks](Pending& into, bool onWorker) { into.ReadUsed(path, *used, light, asBlocks, onWorker); });
    return texture->IsValid() ? texture : nullptr;
}

std::shared_ptr<Texture> Texture::CreateMade(const MadePicture& what) {
    auto texture       = std::make_shared<Texture>();
    texture->path_     = what.recipe;
    texture->width_    = what.width;
    texture->height_   = what.height;
    texture->channels_ = what.channels;
    const bool asBlocks = what.use != TextureUse::Exact && BlockTexturesOn() && BlockSized(what.width, what.height);
    texture->xyOnly_    = asBlocks && what.use == TextureUse::NormalXY;
    auto p              = std::make_shared<Pending>();
    texture->Start(p, asBlocks, [what, asBlocks](Pending& into, bool) { into.ReadMade(what, asBlocks); });
    return texture->IsValid() ? texture : nullptr;
}

// Reads the picture on a worker, or here and now without them (SE_TEXTURE_ASYNC=0). `streamed`: it comes out in blocks,
// and only as many of its levels as are seen need be on the GPU.
bool Texture::Start(std::shared_ptr<Pending> pending, bool streamed, std::function<void(Pending& into, bool onWorker)> read) {
    if (streamed && TextureStreaming::Enabled())
        streamed_ = std::make_shared<StreamedPicture>([read] {
            Pending again;
            read(again, true);
            return std::move(again.blocks);
        });
    const auto run = [pending, read = std::move(read)](bool onWorker) {
        try {
            read(*pending, onWorker);
        } catch (...) {
            pending->ok = false;  // (out of memory: a texture that failed, not a wait for ever)
        }
        pending->done.set_value();
    };
    pending_ = std::move(pending);
    Register(this);
    if (AsyncLoads()) {
        LoadJobs().Submit([run] { run(true); });
        return true;
    }
    run(false);
    Complete();
    return id_ != 0;
}

void Texture::Bind(uint32_t slot) const {
    if (pending_) Complete();
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(GL_TEXTURE_2D, id_);
}

void Texture::Unbind() const {
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool Texture::LoadFromFile(const std::string& path, TextureUse use) {
    SE_LOAD_SCOPE("texture: file");
    path_ = path;
    auto p = std::make_shared<Pending>();
    if (IsDds(path)) {
        DdsInfo     d;
        std::string why;
        if (!ReadDdsHeader(path, d, why)) {
            SE_LOG_ERROR("Texture: '{}': {}", path, why);
            return false;
        }
        width_ = d.width, height_ = d.height, channels_ = d.channels;
        const bool asBlocks = BlockTexturesOn() && BlockSized(width_, height_);
        return Start(p, asBlocks && d.kind == 7, [path, asBlocks](Pending& into, bool) { into.DecodeDds(path, asBlocks); });
    }
    // The header now (the size, and whether it is a picture at all); the rest on a worker.
    {
        SE_LOAD_SCOPE("texture: read header");
        if (!stbi_info(path.c_str(), &width_, &height_, &channels_)) {
            SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
            width_ = height_ = channels_ = 0;
            return false;
        }
    }
    const bool asBlocks = use != TextureUse::Exact && BlockTexturesOn() && BlockSized(width_, height_);
    xyOnly_ = asBlocks && use == TextureUse::NormalXY;
    return Start(p, asBlocks && use == TextureUse::Colour, [path, use, asBlocks](Pending& into, bool onWorker) {
        if (asBlocks) into.ReadAsBlocks(path, use, onWorker);
        else into.DecodePlain(path, onWorker);
    });
}

void Texture::Complete() const {
    std::shared_ptr<Pending> p = std::move(pending_);
    pending_.reset();
    Unregister(this);
    if (!p) return;
    {
        SE_LOAD_SCOPE("texture: wait for decode");
        p->job.wait();
    }
    if (!p->ok) {
        SE_LOG_ERROR("Texture: Failed to load image '{}'", path_);
        return;
    }
    // (Sent at its first use, possibly in the middle of a draw: the texture bound to the unit in
    // use is left as it was.)
    GLint bound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    size_t    compressedBytes = 0;
    const int first = streamed_ && !p->blocks.levels.empty() ? streamed_->FirstAtLoad(p->blocks, p->lastLevel) : 0;
    const int w = std::max(p->w >> first, 1), h = std::max(p->h >> first, 1);
    const std::vector<BlockPicture::Level> cached(p->blocks.levels.begin() + first, p->blocks.levels.end());
    if (p->compressed || p->blocks.format != BlockFormat::None) {
        const std::vector<BlockPicture::Level> levels = p->compressed ? InPlace(p->levels) : cached;
        for (const BlockPicture::Level& l : p->compressed ? levels : p->blocks.levels) compressedBytes += l.size;
        id_ = UploadCompressed(levels, w, h, p->compressed ? p->compressed : GlBlockFormat(p->blocks.format));
        SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels, compressed, {} levels)", path_, p->w, p->h, p->channels, levels.size());
    } else if (!p->blocks.levels.empty()) {
        id_ = UploadLevels(cached, w, h, true);
        SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels, kept exact: blocks too far from it)", path_, p->w, p->h, p->channels);
    } else if (!p->levels.empty()) {
        id_ = UploadLevels(InPlace(p->levels), p->w, p->h, true);
        SE_LOG_INFO("Texture: cut-out '{}' ({}x{}, {:.0f}% kept, {} levels)", path_, p->w, p->h, p->coverage * 100.0f, p->levels.size());
    } else {
        id_ = UploadPlain(p->raw.get(), p->w, p->h, p->channels);
        if (p->channels < 1 || p->channels > 4) SE_LOG_WARN("Texture: Unsupported channel count {} for '{}', treating as RGB", p->channels, path_);
        SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels)", path_, p->w, p->h, p->channels);
    }
    if (id_ != 0 && p->lastLevel >= 0) {
        glBindTexture(GL_TEXTURE_2D, id_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, std::max(p->lastLevel - first, 0));
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
    if (id_ == 0) return;
    if (streamed_) streamed_->Loaded(p->blocks.levels.empty() ? 0 : id_);
    const uint64_t plain = MippedBytes(p->w, p->h, p->channels);
    CountMemory({compressedBytes ? compressedBytes : plain, plain, p->blocks.format});
}

void Texture::CountMemory(const Held& now) const {
    g_textures += (now.bytes ? 1 : 0) - (memory_.bytes ? 1 : 0);
    g_compressed += (now.bytes < now.uncompressedBytes ? 1 : 0) - (memory_.bytes < memory_.uncompressedBytes ? 1 : 0);
    g_bytes += static_cast<int64_t>(now.bytes) - static_cast<int64_t>(memory_.bytes);
    g_uncompressedBytes += static_cast<int64_t>(now.uncompressedBytes) - static_cast<int64_t>(memory_.uncompressedBytes);
    memory_ = now;
}

TextureMemory Texture::Memory() {
    return {static_cast<uint64_t>(g_bytes.load()) - TextureStreaming::Now().released, static_cast<uint64_t>(g_uncompressedBytes.load()), g_textures, g_compressed};
}

BlockFormat Texture::Compression() const {
    if (pending_) Complete();
    return memory_.format;
}

int Texture::FinishLoads() {
    std::vector<const Texture*> waiting;
    {
        std::lock_guard<std::mutex> g(g_pendingLock);
        waiting.assign(g_pending.begin(), g_pending.end());
    }
    int sent = 0;
    for (const Texture* t : waiting) {
        bool still = false;
        {
            std::lock_guard<std::mutex> g(g_pendingLock);
            still = g_pending.count(t) != 0;
        }
        if (still && t->pending_) t->Complete(), ++sent;
    }
    return sent;
}

void Texture::Ask(float uvPerPixel) const {
    if (streamed_) streamed_->Ask(uvPerPixel);
}

int Texture::PendingLoads() {
    std::lock_guard<std::mutex> g(g_pendingLock);
    return static_cast<int>(g_pending.size());
}

void Texture::Release() {
    if (pending_) {
        // (A worker still decoding keeps what it writes into alive itself.)
        Unregister(this);
        pending_.reset();
    }
    CountMemory({});
    streamed_.reset();
    if (id_ != 0) {
        glDeleteTextures(1, &id_);
        id_ = 0;
    }
}

std::shared_ptr<Texture> Texture::CreateFromMemory(
    const uint8_t* data,
    uint32_t width,
    uint32_t height,
    uint8_t channels,
    const std::string& debugName
) {
    if (!data || width == 0 || height == 0 || channels == 0) {
        SE_LOG_ERROR("Texture: Invalid parameters for CreateFromMemory");
        return nullptr;
    }

    auto texture = std::make_shared<Texture>();
    texture->path_ = debugName;

    if (!texture->LoadFromMemory(data, width, height, channels)) {
        return nullptr;
    }

    return texture;
}

bool Texture::LoadFromMemory(const uint8_t* data, uint32_t width, uint32_t height, uint8_t channels) {
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    channels_ = static_cast<int>(channels);
    if (channels < 1 || channels > 4) SE_LOG_WARN("Texture: Unsupported channel count {} for memory texture, treating as RGB", channels);
    id_ = UploadPlain(data, width_, height_, channels_);
    if (id_ == 0) {
        SE_LOG_ERROR("Texture: Failed to generate OpenGL texture for memory data");
        return false;
    }
    SE_LOG_INFO("Texture: Created from memory '{}' ({}x{}, {} channels)", path_, width_, height_, channels_);
    return true;
}

void Texture::SetFromGLHandle(uint32_t glHandle, int width, int height, int channels, const std::string& debugName) {
    Release();
    id_ = glHandle;
    width_ = width;
    height_ = height;
    channels_ = channels;
    path_ = debugName;
}

std::shared_ptr<Texture> Texture::CreateCutoutFromPixels(std::vector<uint8_t> level, int w, int h, float cutoff, const std::string& name, bool repeat) {
    if (w < 1 || h < 1 || level.size() < static_cast<size_t>(w) * h * 4) return nullptr;
    float coverage = 0.0f;
    const std::vector<std::vector<uint8_t>> levels = CutoutLevels(std::move(level), w, h, cutoff, coverage);
    auto texture       = std::make_shared<Texture>();
    texture->path_     = name;
    texture->width_    = w;
    texture->height_   = h;
    texture->channels_ = 4;
    texture->id_       = UploadLevels(InPlace(levels), w, h, repeat);
    SE_LOG_INFO("Texture: cut-out '{}' ({}x{}, {:.0f}% kept, {} levels)", name, w, h, coverage * 100.0f, levels.size());
    return texture;
}

std::shared_ptr<Texture> Texture::CreateCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff) {
    SE_LOAD_SCOPE("texture: cut-out file");
    static std::mutex                                    lock;
    static std::map<std::string, std::weak_ptr<Texture>> made;
    const std::string key = colourPath + "|" + alphaPath + "|" + std::to_string(cutoff);
    {
        std::lock_guard<std::mutex> g(lock);
        auto it = made.find(key);
        if (it != made.end())
            if (auto t = it->second.lock()) return t;
    }
    auto texture   = std::make_shared<Texture>();
    texture->path_ = colourPath;
    int w = 0, h = 0, n = 0, aw = 0, ah = 0, an = 0;
    {
        SE_LOAD_SCOPE("texture: read header");
        if (!stbi_info(colourPath.c_str(), &w, &h, &n) || !stbi_info(alphaPath.c_str(), &aw, &ah, &an) || w < 1 || h < 1) {
            SE_LOG_ERROR("Texture: cut-out '{}' + '{}' could not be read", colourPath, alphaPath);
            return nullptr;
        }
    }
    texture->width_ = w, texture->height_ = h, texture->channels_ = 4;
    const bool asBlocks = BlockTexturesOn() && BlockSized(w, h);
    auto       p        = std::make_shared<Pending>();
    if (!texture->Start(p, asBlocks, [=](Pending& into, bool onWorker) { into.ReadCutout(colourPath, alphaPath, cutoff, asBlocks, onWorker); })) return nullptr;
    std::lock_guard<std::mutex> g(lock);
    made[key] = texture;
    return texture;
}

}  // namespace se
