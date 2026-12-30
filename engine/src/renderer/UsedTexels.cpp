#include "engine/renderer/UsedTexels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace se {
namespace {

constexpr float kGamma = 2.2f;

struct Level {
    int                    w = 0, h = 0;
    std::vector<glm::vec4> texels;
    std::vector<float>     weights;
};

Level Half(const Level& above) {
    Level down{std::max(above.w / 2, 1), std::max(above.h / 2, 1), {}, {}};
    down.texels.resize(static_cast<size_t>(down.w) * down.h),
        down.weights.resize(down.texels.size());
    for (int y = 0; y < down.h; ++y)
        for (int x = 0; x < down.w; ++x) {
            // (Odd sides: the last texel takes in the row left over.)
            const int x0 = x * above.w / down.w, x1 = std::max((x + 1) * above.w / down.w, x0 + 1);
            const int y0 = y * above.h / down.h, y1 = std::max((y + 1) * above.h / down.h, y0 + 1);
            glm::vec4 sum(0.0f);
            float     weight = 0.0f;
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx) {
                    const size_t j = static_cast<size_t>(sy) * above.w + sx;
                    sum += above.texels[j] * above.weights[j], weight += above.weights[j];
                }
            const size_t i  = static_cast<size_t>(y) * down.w + x;
            down.texels[i]  = weight > 0.0f ? sum / weight : glm::vec4(0.0f);
            down.weights[i] = weight / static_cast<float>((x1 - x0) * (y1 - y0));
        }
    return down;
}

void FillUnused(Level& level, const Level& coarser) {
    for (int y = 0; y < level.h; ++y)
        for (int x = 0; x < level.w; ++x) {
            const size_t i = static_cast<size_t>(y) * level.w + x;
            if (level.weights[i] > 0.0f) continue;
            level.texels[i] =
                coarser
                    .texels[static_cast<size_t>(std::min(y * coarser.h / level.h, coarser.h - 1)) *
                                coarser.w +
                            std::min(x * coarser.w / level.w, coarser.w - 1)];
        }
}

std::vector<uint8_t> Stored(const Level& level, bool light) {
    std::vector<uint8_t> out(level.texels.size() * 4);
    for (size_t i = 0; i < level.texels.size(); ++i)
        for (int c = 0; c < 4; ++c) {
            const float v  = std::clamp(level.texels[i][c], 0.0f, 1.0f);
            out[i * 4 + c] = static_cast<uint8_t>(
                std::lround(255.0f * (light && c < 3 ? std::pow(v, 1.0f / kGamma) : v)));
        }
    return out;
}

// The texels of a w x h picture whose middle the triangle holds, and those it only touches.
void FindTexels(const std::array<float, 6>& uv, int w, int h, std::vector<int>& held,
                std::vector<int>& touched) {
    held.clear(), touched.clear();
    const glm::vec2          size(w, h);
    std::array<glm::vec2, 3> p{glm::vec2(uv[0], uv[1]) * size, glm::vec2(uv[2], uv[3]) * size,
                               glm::vec2(uv[4], uv[5]) * size};
    const glm::vec2          ab = p[1] - p[0], ac = p[2] - p[0];
    const float              twice = ab.x * ac.y - ab.y * ac.x;
    if (!std::isfinite(twice)) return;
    if (twice < 0.0f) std::swap(p[1], p[2]);
    // (No more than the picture once over: a triangle that repeats it uses all of it.)
    const glm::ivec2 lo(glm::floor(glm::min(p[0], glm::min(p[1], p[2]))));
    const glm::ivec2 hi = glm::min(glm::ivec2(glm::floor(glm::max(p[0], glm::max(p[1], p[2])))),
                                   lo + glm::ivec2(w - 1, h - 1));
    for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x) {
            const glm::vec2 at(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
            bool            holds = twice != 0.0f, touches = true;
            for (int k = 0; k < 3; ++k) {
                const glm::vec2 edge = p[(k + 1) % 3] - p[k], to = at - p[k];
                const float     side = edge.x * to.y - edge.y * to.x;
                holds                = holds && side >= 0.0f;
                touches = touches && side >= -0.5f * (std::abs(edge.x) + std::abs(edge.y));
            }
            if (holds || touches)
                (holds ? held : touched).push_back(((y % h) + h) % h * w + ((x % w) + w) % w);
        }
}

}  // namespace

void UsedTexels::Add(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, float area) {
    const std::array<float, 6> corners{a.x, a.y, b.x, b.y, c.x, c.y};
    areas_[corners] += area;
    const std::array<float, 8> all{a.x, a.y, b.x, b.y, c.x, c.y, area, 0.0f};
    for (size_t k = 0; k < all.size(); k += 2) {
        uint64_t bits = 0;
        std::memcpy(&bits, &all[k], sizeof bits);
        key_ = (key_ ^ bits) * 0x100000001B3ull;
        key_ ^= key_ >> 29;
    }
}

std::vector<float> UsedTexels::Weights(int w, int h) const {
    std::vector<float> weights(static_cast<size_t>(w) * h, 0.0f);
    std::vector<int>   held, touched;
    for (const auto& [uv, area] : areas_) {
        FindTexels(uv, w, h, held, touched);
        const std::vector<int>& of = held.empty() ? touched : held;
        for (const int i : of)
            weights[static_cast<size_t>(i)] +=
                std::max(area, 1e-12f) / static_cast<float>(of.size());
    }
    return weights;
}

int UsedTexels::LastLevel(int w, int h) const {
    float sum = 0.0f, all = 0.0f;
    for (const auto& [uv, meshArea] : areas_) {
        const glm::vec2 size(w, h), a(uv[0], uv[1]), ab = (glm::vec2(uv[2], uv[3]) - a) * size,
                                                     ac = (glm::vec2(uv[4], uv[5]) - a) * size;
        const float texels = 0.5f * std::abs(ab.x * ac.y - ab.y * ac.x);
        if (!std::isfinite(texels)) continue;
        sum += meshArea * 0.5f * std::log2(std::max(texels, 1.0f)), all += meshArea;
    }
    return all > 0.0f ? static_cast<int>(sum / all) : 0;
}

std::vector<std::vector<uint8_t>> UsedMipLevels(std::vector<uint8_t> rgba, int w, int h,
                                                const UsedTexels& used, bool light) {
    std::vector<Level> levels(1);
    levels[0] = {w, h, std::vector<glm::vec4>(static_cast<size_t>(w) * h), used.Weights(w, h)};
    std::array<float, 256> read{};
    for (int v = 0; v < 256; ++v)
        read[v] = light ? std::pow(static_cast<float>(v) / 255.0f, kGamma)
                        : static_cast<float>(v) / 255.0f;
    for (size_t i = 0; i < levels[0].texels.size(); ++i) {
        const uint8_t* t = &rgba[i * 4];
        levels[0].texels[i] =
            glm::vec4(read[t[0]], read[t[1]], read[t[2]], static_cast<float>(t[3]) / 255.0f);
    }
    while (levels.back().w > 1 || levels.back().h > 1) levels.push_back(Half(levels.back()));
    for (size_t l = levels.size() - 1; l-- > 0;) FillUnused(levels[l], levels[l + 1]);
    std::vector<std::vector<uint8_t>> out;
    for (const Level& level : levels) out.push_back(Stored(level, light));
    return out;
}

}  // namespace se
