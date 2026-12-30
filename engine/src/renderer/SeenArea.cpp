#include "engine/renderer/SeenArea.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <execution>
#include <limits>

namespace se {

namespace {

constexpr int      kAcross = 1024;  // pixels of a picture's side
constexpr size_t   kWays   = 13;    // the lines through a cube's middle and its faces, edges and corners: each seen from both ends
constexpr uint32_t kNone   = UINT32_MAX;

std::array<glm::vec3, kWays> Ways() {
    std::array<glm::vec3, kWays> ways;
    size_t                       n = 0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z)
                if (9 * x + 3 * y + z > 0) ways[n++] = glm::normalize(glm::vec3(x, y, z));
    return ways;
}

// The triangle nearest and the one furthest along a way, for each pixel.
struct Ends {
    std::vector<float>    nearest  = std::vector<float>(size_t(kAcross) * kAcross, std::numeric_limits<float>::max());
    std::vector<float>    furthest = std::vector<float>(size_t(kAcross) * kAcross, std::numeric_limits<float>::lowest());
    std::vector<uint32_t> first    = std::vector<uint32_t>(size_t(kAcross) * kAcross, kNone);
    std::vector<uint32_t> last     = std::vector<uint32_t>(size_t(kAcross) * kAcross, kNone);

    // Corners in pixels, z the way along.
    void Draw(const glm::vec3& a, glm::vec3 b, glm::vec3 c, uint32_t t) {
        const auto cross = [](const glm::vec2& u, const glm::vec2& v) { return u.x * v.y - u.y * v.x; };
        float      twice = cross(glm::vec2(b - a), glm::vec2(c - a));
        if (twice < 0.0f) std::swap(b, c), twice = -twice;
        if (twice <= 0.0f) return;
        const glm::vec2  a2(a), b2(b), c2(c);
        const glm::ivec2 lo = glm::max(glm::ivec2(glm::ceil(glm::min(a2, glm::min(b2, c2)) - 0.5f)), glm::ivec2(0));
        const glm::ivec2 hi = glm::min(glm::ivec2(glm::floor(glm::max(a2, glm::max(b2, c2)) - 0.5f)), glm::ivec2(kAcross - 1));
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                const glm::vec2 p(x + 0.5f, y + 0.5f);
                const float     ofA = cross(c2 - b2, p - b2), ofB = cross(a2 - c2, p - c2), ofC = cross(b2 - a2, p - a2);
                if (ofA < 0.0f || ofB < 0.0f || ofC < 0.0f) continue;
                const size_t at    = static_cast<size_t>(y) * kAcross + static_cast<size_t>(x);
                const float  along = (ofA * a.z + ofB * b.z + ofC * c.z) / twice;
                if (along < nearest[at]) nearest[at] = along, first[at] = t;
                if (along > furthest[at]) furthest[at] = along, last[at] = t;
            }
    }
};

}  // namespace

std::vector<float> SeenArea(const std::vector<glm::vec3>& at, const std::vector<uint32_t>& indices, const glm::vec4& sphere) {
    const std::array<glm::vec3, kWays>    ways  = Ways();
    const float                           pixel = 2.0f * sphere.w / static_cast<float>(kAcross);
    std::array<std::vector<float>, kWays> seen;
    std::for_each(std::execution::par, seen.begin(), seen.end(), [&](std::vector<float>& mine) {
        const glm::vec3 way   = ways[static_cast<size_t>(&mine - seen.data())];
        const glm::vec3 right = glm::normalize(glm::cross(way, std::abs(way.y) > 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0))), up = glm::cross(right, way);
        const auto      on    = [&](uint32_t v) {
            const glm::vec3 p = at[v] - glm::vec3(sphere);
            return glm::vec3(glm::vec2(glm::dot(p, right), glm::dot(p, up)) / pixel + 0.5f * static_cast<float>(kAcross), glm::dot(p, way));
        };
        Ends ends;
        for (size_t i = 0; i + 2 < indices.size(); i += 3) ends.Draw(on(indices[i]), on(indices[i + 1]), on(indices[i + 2]), static_cast<uint32_t>(i / 3));
        mine.assign(indices.size() / 3, 0.0f);
        for (const auto* end : {&ends.first, &ends.last})
            for (const uint32_t t : *end)
                if (t != kNone) mine[t] += pixel * pixel / static_cast<float>(2 * kWays);
    });
    for (size_t w = 1; w < kWays; ++w) std::transform(seen[0].begin(), seen[0].end(), seen[w].begin(), seen[0].begin(), std::plus<>());
    return std::move(seen[0]);
}

}  // namespace se
