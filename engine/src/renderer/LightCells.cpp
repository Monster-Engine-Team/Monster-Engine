#include "engine/renderer/LightCells.h"

#include <emmintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace se::light_cells {

namespace {

constexpr int kCells = kX * kY * kZ, kLanes = 4;
static_assert(kX % kLanes == 0);

// Each slice's depths, and its cells' sides there.
struct Slices {
    alignas(16) float xLo[kZ][kX], xHi[kZ][kX];
    float yLo[kZ][kY], yHi[kZ][kY], zLo[kZ], zHi[kZ];
    float step;

    Slices(float px, float py) : step(std::log(kFar / kNear) / static_cast<float>(kZ)) {
        for (int z = 0; z < kZ; ++z) {
            zLo[z] = kNear * std::exp(step * static_cast<float>(z));
            zHi[z] = z == kZ - 1 ? 1e6f : kNear * std::exp(step * static_cast<float>(z + 1));
            for (int x = 0; x < kX; ++x) Sides(z, x, kX, px, xLo[z][x], xHi[z][x]);
            for (int y = 0; y < kY; ++y) Sides(z, y, kY, py, yLo[z][y], yHi[z][y]);
        }
    }
    void Sides(int z, int cell, int of, float p, float& lo, float& hi) const {
        const float a = (static_cast<float>(cell) / static_cast<float>(of) * 2.0f - 1.0f) / p, b = (static_cast<float>(cell + 1) / static_cast<float>(of) * 2.0f - 1.0f) / p;
        lo = std::min(std::min(a * zLo[z], a * zHi[z]), std::min(b * zLo[z], b * zHi[z]));
        hi = std::max(std::max(a * zLo[z], a * zHi[z]), std::max(b * zLo[z], b * zHi[z]));
    }
    int At(float depth) const { return std::clamp(static_cast<int>(std::floor(std::log(std::max(depth, kNear) / kNear) / step)), 0, kZ - 1); }
};

struct Four {
    __m128 x, y, z;
};
__m128 Dot(const Four& a, const Four& b) { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(a.x, b.x), _mm_mul_ps(a.y, b.y)), _mm_mul_ps(a.z, b.z)); }
Four   All(const glm::vec3& v) { return {_mm_set1_ps(v.x), _mm_set1_ps(v.y), _mm_set1_ps(v.z)}; }

// A sphere in the eye's axes and the cone of it that is lit.
struct Lamp {
    glm::vec3 middle, way;
    float     radius, cosHalf, sinHalf;

    // Of the four cells x..x+3 of a row, those whose part within the sphere's own box, taken as the ball round it, the cone may reach.
    int InCone(const Slices& s, int x, int y, int z) const {
        const Four   lo{_mm_max_ps(_mm_load_ps(&s.xLo[z][x]), _mm_set1_ps(middle.x - radius)), _mm_set1_ps(std::max(s.yLo[z][y], middle.y - radius)), _mm_set1_ps(std::max(-s.zHi[z], middle.z - radius))};
        const Four   hi{_mm_min_ps(_mm_load_ps(&s.xHi[z][x]), _mm_set1_ps(middle.x + radius)), _mm_set1_ps(std::min(s.yHi[z][y], middle.y + radius)), _mm_set1_ps(std::min(-s.zLo[z], middle.z + radius))};
        const __m128 half = _mm_set1_ps(0.5f);
        const Four   tip = All(middle), across{_mm_sub_ps(hi.x, lo.x), _mm_sub_ps(hi.y, lo.y), _mm_sub_ps(hi.z, lo.z)};
        const Four   to{_mm_sub_ps(_mm_mul_ps(_mm_add_ps(lo.x, hi.x), half), tip.x), _mm_sub_ps(_mm_mul_ps(_mm_add_ps(lo.y, hi.y), half), tip.y),
                      _mm_sub_ps(_mm_mul_ps(_mm_add_ps(lo.z, hi.z), half), tip.z)};
        const __m128 ball  = _mm_mul_ps(_mm_sqrt_ps(Dot(across, across)), half), along = Dot(to, All(way));
        const __m128 aside = _mm_sqrt_ps(_mm_max_ps(_mm_sub_ps(Dot(to, to), _mm_mul_ps(along, along)), _mm_setzero_ps()));
        const __m128 past  = _mm_sub_ps(_mm_mul_ps(aside, _mm_set1_ps(cosHalf)), _mm_mul_ps(along, _mm_set1_ps(sinHalf)));
        return _mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(along, _mm_sub_ps(_mm_setzero_ps(), ball)), _mm_cmple_ps(past, ball)));
    }
};

struct Found {
    uint32_t cell, sphere;
};

// Writes the sphere's cells from `out` on (room for all of them) and gives the end.
Found* Reach(const Slices& s, const Lamp& lamp, uint32_t sphere, Found* out) {
    const float  ahead = -lamp.middle.z, r = lamp.radius, r2 = r * r;
    const __m128 cx = _mm_set1_ps(lamp.middle.x), all = _mm_set1_ps(r2);
    for (int z = s.At(ahead - r), last = s.At(ahead + r); z <= last; ++z) {
        const float  dz = ahead - std::clamp(ahead, s.zLo[z], s.zHi[z]), dz2 = dz * dz;
        const __m128 deep = _mm_set1_ps(dz2);
        __m128       dx2[kX / kLanes];
        for (int k = 0; k < kX / kLanes; ++k) {
            const __m128 dx = _mm_sub_ps(cx, _mm_min_ps(_mm_max_ps(cx, _mm_load_ps(&s.xLo[z][k * kLanes])), _mm_load_ps(&s.xHi[z][k * kLanes])));
            dx2[k]          = _mm_mul_ps(dx, dx);
        }
        for (int y = 0; y < kY; ++y) {
            const float dy = lamp.middle.y - std::clamp(lamp.middle.y, s.yLo[z][y], s.yHi[z][y]), dy2 = dy * dy;
            if (dy2 + dz2 > r2) continue;
            const __m128   high = _mm_set1_ps(dy2);
            const uint32_t row  = static_cast<uint32_t>(kX * (y + kY * z));
            for (int k = 0; k < kX / kLanes; ++k) {
                int in = _mm_movemask_ps(_mm_cmple_ps(_mm_add_ps(_mm_add_ps(dx2[k], high), deep), all));
                if (in && lamp.cosHalf > 0.0f) in &= lamp.InCone(s, k * kLanes, y, z);
                for (; in; in &= in - 1) *out++ = {row + static_cast<uint32_t>(k * kLanes + std::countr_zero(static_cast<unsigned>(in))), sphere};
            }
        }
    }
    return out;
}

}  // namespace

bool Sort(const glm::mat4& view, const glm::mat4& projection, const std::vector<glm::vec4>& spheres, const std::vector<glm::vec4>* cones, std::vector<uint32_t>& data) {
    const float px = projection[0][0], py = projection[1][1];
    if (std::abs(projection[3][3]) > 1e-6f || px <= 0.0f || py <= 0.0f) return false;
    static thread_local std::vector<Found> found;
    size_t count = 0;
    const Slices slices(px, py);
    const float  offX = std::sqrt(px * px + 1.0f), offY = std::sqrt(py * py + 1.0f);
    for (size_t i = 0; i < spheres.size(); ++i) {
        const glm::vec3 c     = glm::vec3(view * glm::vec4(glm::vec3(spheres[i]), 1.0f));
        const float     ahead = -c.z, r = spheres[i].w;
        if (ahead + r <= kNear) continue;                                                                  // all of it behind the eye
        if (std::abs(c.x) * px - ahead > r * offX || std::abs(c.y) * py - ahead > r * offY) continue;  // ... or off one side of the view
        const glm::vec4 cone = cones ? (*cones)[i] : glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
        const Lamp      lamp{c, glm::vec3(view * glm::vec4(glm::vec3(cone), 0.0f)), r, cone.w, std::sqrt(std::max(1.0f - cone.w * cone.w, 0.0f))};
        if (found.size() < count + kCells) found.resize(2 * found.size() + kCells);
        count = static_cast<size_t>(Reach(slices, lamp, static_cast<uint32_t>(i), found.data() + count) - found.data());
    }
    // Counted, then each put where its cell's list has got to: in the order of the spheres.
    data.assign(static_cast<size_t>(kCells) * 2 + count, 0u);
    const Found* const end = found.data() + count;
    for (const Found* f = found.data(); f != end; ++f) ++data[static_cast<size_t>(f->cell) * 2 + 1];
    uint32_t next[kCells], at = kCells * 2;
    for (size_t c = 0; c < kCells; ++c) next[c] = data[c * 2] = at, at += data[c * 2 + 1];
    for (const Found* f = found.data(); f != end; ++f) data[next[f->cell]++] = f->sphere;
    return true;
}

}  // namespace se::light_cells
