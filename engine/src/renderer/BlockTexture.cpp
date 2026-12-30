#include "engine/renderer/BlockTexture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include <glm.hpp>

#include "Bc7Codec.h"

namespace se {

namespace {

constexpr int kTexels = 16;  // a block's

struct Block {
    uint8_t rgba[kTexels * 4];
};

Block ReadBlock(const uint8_t* rgba, int w, int h, int bx, int by) {
    Block b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const size_t from = static_cast<size_t>(std::min(by * 4 + y, h - 1)) * w + std::min(bx * 4 + x, w - 1);
            std::memcpy(b.rgba + (y * 4 + x) * 4, rgba + from * 4, 4);
        }
    return b;
}

void WriteBlock(const Block& b, int w, int h, int bx, int by, uint8_t* rgba) {
    for (int y = 0; y < std::min(4, h - by * 4); ++y)
        for (int x = 0; x < std::min(4, w - bx * 4); ++x)
            std::memcpy(rgba + (static_cast<size_t>(by * 4 + y) * w + bx * 4 + x) * 4, b.rgba + (y * 4 + x) * 4, 4);
}

// --- BC4: one channel, two 8-bit ends and 3 bits a texel --------------------------------------------

using Ramp = std::array<int, 8>;

// The eight values of a block, in the order its indices name them (a <= b: six steps, 0 and 255).
Ramp Bc4Ramp(int a, int b) {
    Ramp r{a, b, 0, 0, 0, 0, 0, 255};
    if (a > b)
        for (int i = 1; i < 7; ++i) r[i + 1] = ((7 - i) * a + i * b + 3) / 7;
    else
        for (int i = 1; i < 5; ++i) r[i + 1] = ((5 - i) * a + i * b + 2) / 5;
    return r;
}

struct Bc4Fit {
    int      a = 0, b = 0;
    uint64_t indices = 0;
    int      error   = INT32_MAX;
};

void TryBc4(const uint8_t* texels, int a, int b, Bc4Fit& best) {
    const Ramp ramp = Bc4Ramp(a, b);
    Bc4Fit     fit{a, b, 0, 0};
    for (int i = 0; i < kTexels; ++i) {
        const int v     = texels[i * 4];
        int       index = 0, nearest = INT32_MAX;
        for (int k = 0; k < 8; ++k) {
            const int d = (ramp[k] - v) * (ramp[k] - v);
            if (d < nearest) nearest = d, index = k;
        }
        fit.indices |= static_cast<uint64_t>(index) << (3 * i);
        fit.error += nearest;
        if (fit.error >= best.error) return;
    }
    best = fit;
}

// `texels`: the channel's first byte, one every 4.
void EncodeBc4(const uint8_t* texels, uint8_t* out) {
    int lo = 255, hi = 0, innerLo = 255, innerHi = 0;
    for (int i = 0; i < kTexels; ++i) {
        const int v = texels[i * 4];
        lo = std::min(lo, v), hi = std::max(hi, v);
        if (v > 0) innerLo = std::min(innerLo, v);
        if (v < 255) innerHi = std::max(innerHi, v);
    }
    Bc4Fit best;
    if (lo == hi) {
        best = {lo, lo, 0, 0};
    } else {
        const int step = std::max((hi - lo) / 32, 1);
        for (int up = 0; up < 4; ++up)
            for (int down = 0; down < 4; ++down)
                if (hi - down * step > lo + up * step) TryBc4(texels, hi - down * step, lo + up * step, best);
        if ((lo == 0 || hi == 255) && innerLo <= innerHi) TryBc4(texels, innerLo, innerHi, best);
    }
    out[0] = static_cast<uint8_t>(best.a), out[1] = static_cast<uint8_t>(best.b);
    for (int i = 0; i < 6; ++i) out[2 + i] = static_cast<uint8_t>(best.indices >> (8 * i));
}

void DecodeBc4(const uint8_t* in, uint8_t* texels) {
    const Ramp ramp = Bc4Ramp(in[0], in[1]);
    uint64_t   bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(in[2 + i]) << (8 * i);
    for (int i = 0; i < kTexels; ++i) texels[i * 4] = static_cast<uint8_t>(ramp[(bits >> (3 * i)) & 7u]);
}

size_t BytesABlock(BlockFormat format) { return format == BlockFormat::Bc4 ? 8 : 16; }

void EncodeBlock(BlockFormat format, const Block& b, uint8_t* out, BlockEffort effort) {
    switch (format) {
        case BlockFormat::Bc4: EncodeBc4(b.rgba, out); break;
        case BlockFormat::Bc5: EncodeBc4(b.rgba, out), EncodeBc4(b.rgba + 1, out + 8); break;
        case BlockFormat::Bc7: EncodeBc7(b.rgba, out, effort == BlockEffort::Best); break;
        case BlockFormat::None: break;
    }
}

bool DecodeBlock(BlockFormat format, const uint8_t* in, Block& b) {
    for (int i = 0; i < kTexels; ++i) b.rgba[i * 4] = b.rgba[i * 4 + 1] = b.rgba[i * 4 + 2] = 0, b.rgba[i * 4 + 3] = 255;
    switch (format) {
        case BlockFormat::Bc4: DecodeBc4(in, b.rgba); return true;
        case BlockFormat::Bc5: DecodeBc4(in, b.rgba), DecodeBc4(in + 8, b.rgba + 1); return true;
        case BlockFormat::Bc7: return DecodeBc7(in, b.rgba);
        case BlockFormat::None: break;
    }
    return false;
}

// --- Mip levels -------------------------------------------------------------------------------------

// The two texels one side's linear filter reads for each texel below, and the second one's weight.
struct Tap {
    int   first = 0, second = 0;
    float weight = 0.0f;
};

std::vector<Tap> Taps(int from, int to) {
    std::vector<Tap> taps(static_cast<size_t>(to));
    for (int i = 0; i < to; ++i) {
        const float at    = (static_cast<float>(i) + 0.5f) * static_cast<float>(from) / static_cast<float>(to) - 0.5f;
        const int   first = static_cast<int>(std::floor(at));
        taps[i]           = {std::clamp(first, 0, from - 1), std::clamp(first + 1, 0, from - 1), at - static_cast<float>(first)};
    }
    return taps;
}

// Texels in 1/256ths. A level made from rounded ones adds each one's half up: 1/255 too bright by the last.
constexpr float kFine = 256.0f;

std::vector<uint8_t> Rounded(const std::vector<uint16_t>& fine) {
    std::vector<uint8_t> out(fine.size());
    for (size_t i = 0; i < fine.size(); ++i) out[i] = static_cast<uint8_t>((fine[i] + 128) >> 8);
    return out;
}

std::vector<uint16_t> HalfLevel(const std::vector<uint16_t>& above, int w, int h) {
    const int              nw = std::max(w / 2, 1), nh = std::max(h / 2, 1);
    const std::vector<Tap> across = Taps(w, nw), down = Taps(h, nh);
    std::vector<uint16_t>  out(static_cast<size_t>(nw) * nh * 4);
    for (int y = 0; y < nh; ++y) {
        const uint16_t* row0 = above.data() + static_cast<size_t>(down[y].first) * w * 4;
        const uint16_t* row1 = above.data() + static_cast<size_t>(down[y].second) * w * 4;
        for (int x = 0; x < nw; ++x) {
            const int   a = across[x].first * 4, b = across[x].second * 4;
            const float u = across[x].weight, v = down[y].weight;
            for (int c = 0; c < 4; ++c) {
                const float top = static_cast<float>(row0[a + c]) * (1.0f - u) + static_cast<float>(row0[b + c]) * u;
                const float low = static_cast<float>(row1[a + c]) * (1.0f - u) + static_cast<float>(row1[b + c]) * u;
                out[(static_cast<size_t>(y) * nw + x) * 4 + c] = static_cast<uint16_t>(top * (1.0f - v) + low * v + 0.5f);
            }
        }
    }
    return out;
}

}  // namespace

size_t BlockBytes(BlockFormat format, int w, int h) {
    if (format == BlockFormat::None) return 0;
    return static_cast<size_t>((w + 3) / 4) * static_cast<size_t>((h + 3) / 4) * BytesABlock(format);
}

std::vector<uint8_t> EncodeBlocks(BlockFormat format, const uint8_t* rgba, int w, int h, BlockEffort effort) {
    std::vector<uint8_t> out(BlockBytes(format, w, h));
    uint8_t*             to = out.data();
    if (out.empty()) return out;
    for (int by = 0; by < (h + 3) / 4; ++by)
        for (int bx = 0; bx < (w + 3) / 4; ++bx, to += BytesABlock(format)) EncodeBlock(format, ReadBlock(rgba, w, h, bx, by), to, effort);
    return out;
}

bool DecodeBlocks(BlockFormat format, const uint8_t* blocks, int w, int h, std::vector<uint8_t>& rgba) {
    rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    if (format == BlockFormat::None) return false;
    bool valid = true;
    for (int by = 0; by < (h + 3) / 4; ++by)
        for (int bx = 0; bx < (w + 3) / 4; ++bx, blocks += BytesABlock(format)) {
            Block b;
            valid = DecodeBlock(format, blocks, b) && valid;
            WriteBlock(b, w, h, bx, by, rgba.data());
        }
    return valid;
}

std::vector<std::vector<uint8_t>> MipLevels(std::vector<uint8_t> rgba, int w, int h) {
    std::vector<std::vector<uint8_t>> levels;
    std::vector<uint16_t>             fine(rgba.size());
    for (size_t i = 0; i < rgba.size(); ++i) fine[i] = static_cast<uint16_t>(rgba[i] * static_cast<int>(kFine));
    levels.push_back(std::move(rgba));
    while (w > 1 || h > 1) {
        fine = HalfLevel(fine, w, h);
        levels.push_back(Rounded(fine));
        w = std::max(w / 2, 1), h = std::max(h / 2, 1);
    }
    return levels;
}

void MakeNormalsUnit(std::vector<std::vector<uint8_t>>& levels, size_t first) {
    for (size_t l = first; l < levels.size(); ++l) {
        for (size_t i = 0; i < levels[l].size(); i += 4) {
            uint8_t*        texel  = &levels[l][i];
            const glm::vec3 normal = glm::vec3(texel[0], texel[1], texel[2]) / 127.5f - 1.0f;
            const float     length = glm::length(normal);
            if (length < 1e-3f) continue;
            for (int c = 0; c < 3; ++c) texel[c] = static_cast<uint8_t>(std::lround((normal[c] / length + 1.0f) * 127.5f));
        }
    }
}

}  // namespace se
