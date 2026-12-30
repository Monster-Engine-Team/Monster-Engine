#include "engine/renderer/Texture.h"

#include <glad/glad.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/BlockTextureCache.h"
#include <stb_image.h>

// S3TC (BC1 to BC3) is an extension's: glad's core header leaves its names out.
#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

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

// --- DDS: block-compressed pictures, sent as they are ----------------------------------------------

// What a .dds file holds, from its header.
struct DdsInfo {
    int      width = 0, height = 0, levels = 1, channels = 0;
    GLenum   format = 0;  // GL's compressed format
    int      kind   = 0;  // 1 BC1, 2 BC2, 3 BC3, 4 BC4, 5 BC5, 7 BC7
    int      block  = 0;  // bytes of a 4x4 block
    size_t   data   = 0;  // where the first level starts
};

bool IsDds(const std::string& path) {
    if (path.size() < 4) return false;
    std::string ext = path.substr(path.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".dds";
}

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// The header (the first 148 bytes, or 128 without a DX10 part). False: not a picture this reads.
bool ParseDds(const uint8_t* h, size_t n, DdsInfo& out, std::string& why) {
    if (n < 128 || std::memcmp(h, "DDS ", 4) != 0) return why = "not a DDS file", false;
    out.height = static_cast<int>(U32(h + 12));
    out.width  = static_cast<int>(U32(h + 16));
    const uint32_t flags = U32(h + 8), mips = U32(h + 28), four = U32(h + 84);
    out.levels = (flags & 0x20000u) && mips > 0 ? static_cast<int>(mips) : 1;  // DDSD_MIPMAPCOUNT
    out.data   = 128;
    auto set = [&](int kind) {
        out.kind  = kind;
        out.block = kind == 1 || kind == 4 ? 8 : 16;
        switch (kind) {
            case 1: out.format = GL_COMPRESSED_RGB_S3TC_DXT1_EXT, out.channels = 3; break;
            case 2: out.format = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, out.channels = 4; break;
            case 3: out.format = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, out.channels = 4; break;
            case 4: out.format = GL_COMPRESSED_RED_RGTC1, out.channels = 1; break;
            case 5: out.format = GL_COMPRESSED_RG_RGTC2, out.channels = 2; break;
            case 7: out.format = GL_COMPRESSED_RGBA_BPTC_UNORM, out.channels = 4; break;
        }
    };
    auto fourcc = [](const char* s) { return static_cast<uint32_t>(s[0]) | static_cast<uint32_t>(s[1]) << 8 | static_cast<uint32_t>(s[2]) << 16 | static_cast<uint32_t>(s[3]) << 24; };
    if (four == fourcc("DXT1")) set(1);
    else if (four == fourcc("DXT2") || four == fourcc("DXT3")) set(2);
    else if (four == fourcc("DXT4") || four == fourcc("DXT5")) set(3);
    else if (four == fourcc("ATI1") || four == fourcc("BC4U")) set(4);
    else if (four == fourcc("ATI2") || four == fourcc("BC5U")) set(5);
    else if (four == fourcc("DX10")) {
        if (n < 148) return why = "DX10 header cut short", false;
        out.data = 148;
        switch (U32(h + 128)) {  // DXGI_FORMAT
            case 70: case 71: case 72: set(1); break;
            case 73: case 74: case 75: set(2); break;
            case 76: case 77: case 78: set(3); break;
            case 79: case 80: set(4); break;
            case 82: case 83: set(5); break;
            case 97: case 98: case 99: set(7); break;
            default: return why = "DXGI format " + std::to_string(U32(h + 128)) + " not read (BC1 to BC5 and BC7 only)", false;
        }
        if (U32(h + 140) > 1) return why = "texture arrays not read", false;
    } else return why = "pixel format not block-compressed (BC1 to BC5 and BC7 only)", false;
    if (out.width < 1 || out.height < 1) return why = "empty picture", false;
    if (out.kind == 7) return true;  // (its rows are turned over texel by texel)
    // Turning the rows over moves whole blocks: a height of 4 or more must be blocks only.
    for (int l = 0; l < out.levels; ++l) {
        const int lh = std::max(out.height >> l, 1);
        if (lh >= 4 && lh % 4 != 0) return why = "height " + std::to_string(lh) + " is not a multiple of 4", false;
    }
    return true;
}

size_t DdsLevelBytes(const DdsInfo& d, int level) {
    const size_t bw = static_cast<size_t>(std::max((std::max(d.width >> level, 1) + 3) / 4, 1));
    const size_t bh = static_cast<size_t>(std::max((std::max(d.height >> level, 1) + 3) / 4, 1));
    return bw * bh * static_cast<size_t>(d.block);
}

// A block's first `rows` pixel rows in reverse order. Colour (BC1's, BC2's and BC3's second half):
// one index byte a row. Alpha as BC4 (BC3's first half, each half of BC5): 12 bits a row. BC2's
// alpha: two bytes a row.
void FlipColour(uint8_t* b, int rows) { std::reverse(b + 4, b + 4 + rows); }
void FlipBc4(uint8_t* b, int rows) {
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(b[2 + i]) << (8 * i);
    uint64_t r[4];
    for (int k = 0; k < 4; ++k) r[k] = (bits >> (12 * k)) & 0xFFFu;
    std::reverse(r, r + rows);
    bits = 0;
    for (int k = 0; k < 4; ++k) bits |= r[k] << (12 * k);
    for (int i = 0; i < 6; ++i) b[2 + i] = static_cast<uint8_t>(bits >> (8 * i));
}
void FlipBc2Alpha(uint8_t* b, int rows) {
    for (int k = 0; k < rows / 2; ++k) std::swap_ranges(b + 2 * k, b + 2 * k + 2, b + 2 * (rows - 1 - k));
}
void FlipBlock(uint8_t* b, int kind, int rows) {
    switch (kind) {
        case 1: FlipColour(b, rows); break;
        case 2: FlipBc2Alpha(b, rows), FlipColour(b + 8, rows); break;
        case 3: FlipBc4(b, rows), FlipColour(b + 8, rows); break;
        case 4: FlipBc4(b, rows); break;
        case 5: FlipBc4(b, rows), FlipBc4(b + 8, rows); break;
    }
}

// One level turned bottom first: the rows of blocks in reverse order, and the pixel rows in each.
void FlipDdsLevel(std::vector<uint8_t>& level, const DdsInfo& d, int l) {
    const int    w = std::max(d.width >> l, 1), h = std::max(d.height >> l, 1);
    const int    bw = std::max((w + 3) / 4, 1), bh = std::max((h + 3) / 4, 1);
    const size_t row = static_cast<size_t>(bw) * d.block;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < bh / 2; ++y) {
        uint8_t* a = level.data() + static_cast<size_t>(y) * row;
        uint8_t* b = level.data() + static_cast<size_t>(bh - 1 - y) * row;
        std::memcpy(tmp.data(), a, row), std::memcpy(a, b, row), std::memcpy(b, tmp.data(), row);
    }
    const int rows = std::min(h, 4);
    for (size_t i = 0; i < level.size(); i += static_cast<size_t>(d.block)) FlipBlock(level.data() + i, d.kind, rows);
}

bool ReadDdsHeader(const std::string& path, DdsInfo& out, std::string& why) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return why = "cannot open", false;
    uint8_t h[148] = {};
    f.read(reinterpret_cast<char*>(h), sizeof h);
    return ParseDds(h, static_cast<size_t>(f.gcount()), out, why);
}

// Every level the file holds, bottom first (BC7's top first, as they are in the file).
bool ReadDds(const std::string& path, DdsInfo& d, std::vector<std::vector<uint8_t>>& levels, std::string& why) {
    if (!ReadDdsHeader(path, d, why)) return false;
    std::ifstream f(path, std::ios::binary);
    f.seekg(static_cast<std::streamoff>(d.data));
    levels.clear();
    for (int l = 0; l < d.levels; ++l) {
        std::vector<uint8_t> level(DdsLevelBytes(d, l));
        f.read(reinterpret_cast<char*>(level.data()), static_cast<std::streamsize>(level.size()));
        if (static_cast<size_t>(f.gcount()) != level.size()) {
            if (l == 0) return why = "file cut short", false;
            break;  // (the levels read so far still make a picture)
        }
        if (d.kind != 7) FlipDdsLevel(level, d, l);
        levels.push_back(std::move(level));
    }
    d.levels = static_cast<int>(levels.size());
    return true;
}

// A BC7 file's levels as RGBA8, bottom first, down to 1 x 1 (those the file lacks made from its last):
// a BC7 block's rows cannot be turned over in place, as its texels are grouped by fixed patterns.
bool DecodeBc7Dds(const DdsInfo& d, const std::vector<std::vector<uint8_t>>& blocks, std::vector<std::vector<uint8_t>>& levels) {
    SE_LOAD_SCOPE("texture: decode dds bc7");
    int w = d.width, h = d.height;
    levels.clear();
    for (size_t l = 0; l < blocks.size(); ++l) {
        w = std::max(d.width >> l, 1), h = std::max(d.height >> l, 1);
        std::vector<uint8_t> rgba;
        if (!DecodeBlocks(BlockFormat::Bc7, blocks[l].data(), w, h, rgba)) return false;
        const size_t row = static_cast<size_t>(w) * 4;
        for (int y = 0; y < h / 2; ++y) std::swap_ranges(rgba.begin() + y * row, rgba.begin() + (y + 1) * row, rgba.begin() + (h - 1 - y) * row);
        levels.push_back(std::move(rgba));
    }
    if (levels.empty()) return false;
    std::vector<uint8_t> last = std::move(levels.back());
    levels.pop_back();
    for (std::vector<uint8_t>& level : MipLevels(std::move(last), w, h)) levels.push_back(std::move(level));
    return true;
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
    const auto read     = [p, path, used, light, asBlocks](bool onWorker) {
        try {
            p->ReadUsed(path, *used, light, asBlocks, onWorker);
        } catch (...) {
            p->ok = false;
        }
        p->done.set_value();
    };
    p->lastLevel     = used->LastLevel(texture->width_, texture->height_);
    const bool later = AsyncLoads();
    SE_LOG_INFO("Texture: '{}': mip levels of what the mesh uses, 0 to {}", path, p->lastLevel);
    if (later) LoadJobs().Submit([read] { read(true); });
    else read(false);
    texture->pending_ = std::move(p);
    Register(texture.get());
    if (!later) texture->Complete();
    return texture->IsValid() ? texture : nullptr;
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
        if (!AsyncLoads()) {
            p->DecodeDds(path, asBlocks);
            p->done.set_value();
            if (!p->ok) return false;
            pending_ = std::move(p);
            Register(this);
            Complete();
            return id_ != 0;
        }
        LoadJobs().Submit([p, path, asBlocks] {
            try {
                p->DecodeDds(path, asBlocks);
            } catch (...) {
                p->ok = false;
            }
            p->done.set_value();
        });
        pending_ = std::move(p);
        Register(this);
        return true;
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
    const auto read     = [p, path, use, asBlocks](bool onWorker) {
        if (asBlocks) p->ReadAsBlocks(path, use, onWorker);
        else p->DecodePlain(path, onWorker);
    };
    if (!AsyncLoads()) {
        read(false);
        p->done.set_value();
        if (!p->ok) {
            SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
            return false;
        }
        pending_ = std::move(p);
        Register(this);
        Complete();
        return id_ != 0;
    }
    LoadJobs().Submit([p, read] {
        try {
            read(true);
        } catch (...) {
            p->ok = false;  // (out of memory: a texture that failed, not a wait for ever)
        }
        p->done.set_value();
    });
    pending_ = std::move(p);
    Register(this);
    return true;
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
    size_t compressedBytes = 0;
    if (p->compressed || p->blocks.format != BlockFormat::None) {
        const std::vector<BlockPicture::Level> levels = p->compressed ? InPlace(p->levels) : p->blocks.levels;
        for (const BlockPicture::Level& l : levels) compressedBytes += l.size;
        id_ = UploadCompressed(levels, p->w, p->h, p->compressed ? p->compressed : GlBlockFormat(p->blocks.format));
        SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels, compressed, {} levels)", path_, p->w, p->h, p->channels, levels.size());
    } else if (!p->blocks.levels.empty()) {
        id_ = UploadLevels(p->blocks.levels, p->w, p->h, true);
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
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, p->lastLevel);
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
    if (id_ == 0) return;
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
    return {static_cast<uint64_t>(g_bytes.load()), static_cast<uint64_t>(g_uncompressedBytes.load()), g_textures, g_compressed};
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
    auto p         = std::make_shared<Pending>();
    if (!AsyncLoads()) {
        int w = 0, h = 0, n = 0;
        const bool asBlocks = stbi_info(colourPath.c_str(), &w, &h, &n) && BlockTexturesOn() && BlockSized(w, h);
        p->ReadCutout(colourPath, alphaPath, cutoff, asBlocks, false);
        p->done.set_value();
        if (!p->ok) {
            SE_LOG_ERROR("Texture: cut-out '{}' + '{}' could not be read", colourPath, alphaPath);
            return nullptr;
        }
        texture->width_ = p->w, texture->height_ = p->h, texture->channels_ = 4;
        texture->pending_ = std::move(p);
        Register(texture.get());
        texture->Complete();
    } else {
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
        LoadJobs().Submit([p, colourPath, alphaPath, cutoff, asBlocks] {
            try {
                p->ReadCutout(colourPath, alphaPath, cutoff, asBlocks, true);
            } catch (...) {
                p->ok = false;
            }
            p->done.set_value();
        });
        texture->pending_ = std::move(p);
        Register(texture.get());
    }
    std::lock_guard<std::mutex> g(lock);
    made[key] = texture;
    return texture;
}

}  // namespace se
