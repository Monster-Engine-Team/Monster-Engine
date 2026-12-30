// used_texels_check: the mip levels of a picture of which a mesh shows only a part hold the colour
// of that part, by how much of the mesh shows it, and the last one read is no coarser than the
// triangles.
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "engine/renderer/UsedTexels.h"

namespace {

constexpr int kSide = 64;

int failed = 0;

void Check(bool good, const char* what) {
    std::printf("%s %s\n", good ? "ok  " : "FAIL", what);
    failed += good ? 0 : 1;
}

struct Colour {
    int r = 0, g = 0, b = 0;
};

// Black, but for a square of 16 texels at each end of the diagonal.
std::vector<uint8_t> Sheet(const Colour& low, const Colour& high) {
    std::vector<uint8_t> rgba(kSide * kSide * 4, 0);
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const bool     a = x < 16 && y < 16, b = x >= 48 && y >= 48;
            const Colour   c = a ? low : b ? high : Colour{};
            uint8_t* const t = &rgba[(y * kSide + x) * 4];
            t[0] = static_cast<uint8_t>(c.r), t[1] = static_cast<uint8_t>(c.g),
            t[2] = static_cast<uint8_t>(c.b), t[3] = 255;
        }
    return rgba;
}

// The square from `from`, a quarter of the picture's side, as two triangles of `area` m2 in all.
void AddSquare(se::UsedTexels& used, glm::vec2 from, float area) {
    const glm::vec2 x(0.25f, 0.0f), y(0.0f, 0.25f);
    used.Add(from, from + x, from + x + y, 0.5f * area);
    used.Add(from, from + y, from + x + y, 0.5f * area);  // (turned the other way: a mirrored leaf)
}

bool Near(const uint8_t* texel, const Colour& c, int by) {
    return std::abs(texel[0] - c.r) <= by && std::abs(texel[1] - c.g) <= by &&
           std::abs(texel[2] - c.b) <= by;
}

bool AllNear(const std::vector<std::vector<uint8_t>>& levels, const Colour& c) {
    for (const auto& level : levels)
        for (size_t i = 0; i < level.size(); i += 4)
            if (!Near(&level[i], c, 1)) return false;
    return true;
}

}  // namespace

int main() {
    const Colour green{60, 120, 30}, brown{120, 70, 40};

    se::UsedTexels one;
    AddSquare(one, glm::vec2(0.0f), 1.0f);
    const auto levels = se::UsedMipLevels(Sheet(green, brown), kSide, kSide, one, true);
    Check(levels.size() == 7 && levels.back().size() == 4, "every level down to 1 x 1");
    Check(AllNear(levels, green),
          "the background and what no triangle shows stay out of every level");
    Check(
        Near(&se::UsedMipLevels(Sheet(green, brown), kSide, kSide, one, false).back()[0], green, 1),
        "... of a picture that is no colour too");

    se::UsedTexels wrapped;
    AddSquare(wrapped, glm::vec2(-3.0f, 2.0f), 1.0f);
    Check(AllNear(se::UsedMipLevels(Sheet(green, brown), kSide, kSide, wrapped, true), green),
          "texture coordinates past the picture's edge");

    se::UsedTexels both;
    AddSquare(both, glm::vec2(0.0f), 3.0f);
    AddSquare(both, glm::vec2(0.75f), 1.0f);
    const auto mixed = [](int a, int b) {
        return static_cast<int>(
            std::lround(255.0f * std::pow(0.75f * std::pow(a / 255.0f, 2.2f) +
                                              0.25f * std::pow(b / 255.0f, 2.2f),
                                          1.0f / 2.2f)));
    };
    const Colour mean{mixed(green.r, brown.r), mixed(green.g, brown.g), mixed(green.b, brown.b)};
    Check(
        Near(&se::UsedMipLevels(Sheet(green, brown), kSide, kSide, both, true).back()[0], mean, 1),
        "the last level is the mesh's mean light, by area");

    Check(one.LastLevel(kSide, kSide) == 3, "triangles of 128 texels: levels to 8 x 8 texels");
    se::UsedTexels thin;
    thin.Add(glm::vec2(0.0f), glm::vec2(0.5f, 0.0f), glm::vec2(1.0f, 0.0f), 1.0f);
    Check(thin.LastLevel(kSide, kSide) == 0 &&
              se::UsedMipLevels(Sheet(green, brown), kSide, kSide, thin, true).size() == 7,
          "a triangle with no width in the picture");

    Check(one.Key() != both.Key() && one.Key() != wrapped.Key(), "other triangles, another key");
    Check(se::UsedTexels().Empty() && !one.Empty(), "nothing used");
    std::printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed ? 1 : 0;
}
