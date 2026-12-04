#include "engine/physics/OceanWaves.h"

#include <algorithm>
#include <cmath>

namespace se {

namespace {

constexpr float kTwoPi = 6.28318531f;

float Hash(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12, h *= 0x297A2D39u, h ^= h >> 15;
    return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
}

}  // namespace

float OceanFloor::At(float x, float z) const {
    if (Empty()) return -1e9f;
    const float fx = std::clamp((x - corner.x) / spacing, 0.0f, static_cast<float>(columns - 1));
    const float fz = std::clamp((z - corner.y) / spacing, 0.0f, static_cast<float>(rows - 1));
    const int   i = std::min(static_cast<int>(fx), columns - 2), j = std::min(static_cast<int>(fz), rows - 2);
    const float u = fx - static_cast<float>(i), v = fz - static_cast<float>(j);
    const std::vector<float>& h = *heights;
    auto at = [&](int a, int b) { return h[static_cast<size_t>(b * columns + a)]; };
    return (at(i, j) * (1.0f - u) + at(i + 1, j) * u) * (1.0f - v) + (at(i, j + 1) * (1.0f - u) + at(i + 1, j + 1) * u) * v;
}

void OceanWaves::Derive(Derived* out, int& count) const {
    count = 0;
    for (const OceanWave& w : waves) {
        if (count >= kMaxWaves) break;
        if (w.length <= 0.0f || w.height == 0.0f) continue;
        Derived& d = out[count++];
        d.dir      = glm::length(w.dir) > 0.0f ? glm::normalize(w.dir) : glm::vec2(1.0f, 0.0f);
        d.k        = kTwoPi / w.length;
        d.omega    = std::sqrt(gravity * d.k);  // deep water: omega^2 = g k
        d.amp      = w.height;
        d.phase    = w.phase;
    }
}

float OceanWaves::Shoal(glm::vec2 rest) const {
    if (floor.Empty()) return 1.0f;
    const float depth = level - floor.At(rest.x, rest.y);
    if (depth <= 0.0f) return 0.0f;
    float sum = 0.0f;
    for (const OceanWave& w : waves) sum += std::abs(w.height);
    if (sum <= 0.0f) return 1.0f;
    // A crest stands at most about 0.4 of the depth over the level (H/d ~ 0.78); a soft cap.
    const float r = 0.4f * depth / sum;
    return r / std::pow(1.0f + r * r * r * r, 0.25f);
}

namespace {

glm::vec3 PointOf(const OceanWaves::Derived* d, int n, float level, float chop, float s, glm::vec2 rest, float t) {
    glm::vec3 p{rest.x, level, rest.y};
    for (int i = 0; i < n; ++i) {
        const float th = d[i].k * glm::dot(d[i].dir, rest) - d[i].omega * t + d[i].phase;
        const float a = s * d[i].amp, c = std::cos(th);
        p.x += chop * a * d[i].dir.x * c;
        p.z += chop * a * d[i].dir.y * c;
        p.y += a * std::sin(th);
    }
    return p;
}

}  // namespace

glm::vec3 OceanWaves::Point(glm::vec2 rest, float t) const {
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    return PointOf(d, n, level, chop, Shoal(rest), rest, t);
}

float OceanWaves::Height(glm::vec2 at, float t, glm::vec2* rest) const {
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    // The water over `at` is from somewhere a little off it (it moves to and fro): find where.
    glm::vec2 x0 = at;
    glm::vec3 p  = PointOf(d, n, level, chop, Shoal(x0), x0, t);
    for (int it = 0; it < 6 && n > 0; ++it) {
        const glm::vec2 miss = at - glm::vec2(p.x, p.z);
        if (glm::dot(miss, miss) < 1e-8f) break;
        x0 += miss;
        p = PointOf(d, n, level, chop, Shoal(x0), x0, t);
    }
    if (rest) *rest = x0;
    return p.y;
}

void OceanWaves::Surface(glm::vec2 rest, float t, glm::vec3* normal, float* fold) const {
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    const float s = Shoal(rest);
    // The surface's two tangents along x and z at rest (dP/dx0, dP/dz0).
    glm::vec3 tx{1.0f, 0.0f, 0.0f}, tz{0.0f, 0.0f, 1.0f};
    for (int i = 0; i < n; ++i) {
        const float th = d[i].k * glm::dot(d[i].dir, rest) - d[i].omega * t + d[i].phase;
        const float a = s * d[i].amp, ak = a * d[i].k, S = std::sin(th), C = std::cos(th);
        const float q = chop * ak * S;
        const glm::vec2 dd = d[i].dir;
        tx += glm::vec3(-q * dd.x * dd.x, ak * dd.x * C, -q * dd.x * dd.y);
        tz += glm::vec3(-q * dd.x * dd.y, ak * dd.y * C, -q * dd.y * dd.y);
    }
    if (normal) *normal = glm::normalize(glm::cross(tz, tx));
    if (fold) *fold = tx.x * tz.z - tx.z * tz.x;
}

glm::vec3 OceanWaves::Velocity(glm::vec2 rest, float t, float depth) const {
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    const float s = Shoal(rest);
    glm::vec3   v{0.0f};
    for (int i = 0; i < n; ++i) {
        const float th = d[i].k * glm::dot(d[i].dir, rest) - d[i].omega * t + d[i].phase;
        // The circles shrink with depth as e^-kz.
        const float o = s * d[i].amp * d[i].omega * std::exp(-d[i].k * std::max(depth, 0.0f));
        v += glm::vec3(d[i].dir.x * chop * o * std::sin(th), -o * std::cos(th), d[i].dir.y * chop * o * std::sin(th));
    }
    return v;
}

float OceanWaves::Reach() const {
    float sum = 0.0f;
    int   n   = 0;
    for (const OceanWave& w : waves)
        if (n++ < kMaxWaves) sum += std::abs(w.height);
    return sum;
}

float OceanWaves::WhitecapShare(glm::vec2 at, float size, float t, int samples) const {
    if (foamFold < -1e8f || samples < 1) return 0.0f;
    int white = 0;
    for (int j = 0; j < samples; ++j)
        for (int i = 0; i < samples; ++i) {
            const glm::vec2 p = at + size * (glm::vec2((static_cast<float>(i) + 0.5f) / samples, (static_cast<float>(j) + 0.5f) / samples) - 0.5f);
            float           f = 1.0f;
            Surface(p, t, nullptr, &f);
            white += f < foamFold ? 1 : 0;
        }
    return static_cast<float>(white) / static_cast<float>(samples * samples);
}

OceanWaves OceanWaves::FromWind(float speed, glm::vec2 way, uint32_t seed) {
    OceanWaves o;
    const float U  = std::max(speed, 0.5f);
    const float g  = o.gravity;
    const glm::vec2 wind = glm::length(way) > 0.0f ? glm::normalize(way) : glm::vec2(1.0f, 0.0f);
    // Pierson-Moskowitz: S(w) = a g^2 / w^5 exp(-1.25 (wp / w)^4), its peak at wp = 0.877 g / U.
    const float wp = 0.877f * g / U, alpha = 0.0081f;
    const float lo = 0.75f * wp, hi = 3.2f * wp;
    const int   n  = kMaxWaves;
    for (int i = 0; i < n; ++i) {
        const float w0 = lo * std::pow(hi / lo, static_cast<float>(i) / n), w1 = lo * std::pow(hi / lo, static_cast<float>(i + 1) / n);
        const float w  = std::sqrt(w0 * w1);
        const float S  = alpha * g * g / std::pow(w, 5.0f) * std::exp(-1.25f * std::pow(wp / w, 4.0f));
        OceanWave   wave;
        wave.height = std::sqrt(2.0f * S * (w1 - w0));
        wave.length = kTwoPi * g / (w * w);
        // The long waves come nearly down the wind; the short ones spread wider (alternately to
        // either side, so no two run quite together).
        const float spread = (0.15f + 0.55f * static_cast<float>(i) / (n - 1)) * (0.5f + Hash(seed, 2u * i));
        const float ang    = (i % 2 == 0 ? 1.0f : -1.0f) * spread;
        wave.dir   = glm::vec2(std::cos(ang) * wind.x - std::sin(ang) * wind.y, std::sin(ang) * wind.x + std::cos(ang) * wind.y);
        wave.phase = kTwoPi * Hash(seed, 2u * i + 1u);
        o.waves.push_back(wave);
    }
    // A wind sea is choppier than a swell; whitecaps from about 4 m/s (Beaufort 3, scattered white
    // horses) on, their share of the surface as measured at sea (Monahan: 3.84e-6 U^3.41): the fold
    // they start at is the one only that share of the surface goes under.
    o.chop = 1.0f + 0.6f * std::clamp((U - 3.0f) / 9.0f, 0.0f, 1.0f);
    const float share = U < 3.5f ? 0.0f : 3.84e-6f * std::pow(U, 3.41f);
    if (share > 0.0f) {
        const float      Lp = kTwoPi * g / (wp * wp);
        std::vector<float> folds;
        const int        m = 48;
        for (int k = 0; k < 4; ++k)
            for (int j = 0; j < m; ++j)
                for (int i = 0; i < m; ++i) {
                    const glm::vec2 p = 4.0f * Lp * glm::vec2((i + 0.5f) / m, (j + 0.5f) / m) + glm::vec2(37.0f * k, 11.0f * k);
                    float           f = 1.0f;
                    o.Surface(p, 3.7f * static_cast<float>(k), nullptr, &f);
                    folds.push_back(f);
                }
        const size_t at = std::min(folds.size() - 1, static_cast<size_t>(share * static_cast<float>(folds.size())));
        std::nth_element(folds.begin(), folds.begin() + static_cast<std::ptrdiff_t>(at), folds.end());
        o.foamFold = folds[at];
    }
    return o;
}

}  // namespace se
