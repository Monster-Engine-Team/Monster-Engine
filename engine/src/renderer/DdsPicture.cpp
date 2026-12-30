#include "DdsPicture.h"

#include <glad/glad.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>

#include "engine/core/LoadProfile.h"
#include "engine/renderer/BlockTexture.h"

// S3TC (BC1 to BC3) is an extension's: glad's core header leaves its names out.
#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

namespace se {

namespace {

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

}  // namespace

bool IsDds(const std::string& path) {
    if (path.size() < 4) return false;
    std::string ext = path.substr(path.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".dds";
}

bool ReadDdsHeader(const std::string& path, DdsInfo& out, std::string& why) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return why = "cannot open", false;
    uint8_t h[148] = {};
    f.read(reinterpret_cast<char*>(h), sizeof h);
    return ParseDds(h, static_cast<size_t>(f.gcount()), out, why);
}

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

}  // namespace se
