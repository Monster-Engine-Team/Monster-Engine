#include "engine/physics/OceanWaves.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>

namespace se {

namespace {

constexpr float kTwoPi = 6.28318531f;
// The most significant height a depth holds in the surf, over the depth (inner surf zones: Hrms
// about 0.42 of the depth, Thornton and Guza 1982; Hs about 1.4 Hrms).
constexpr float kSurf = 0.55f;
// Shallower than this (m) the ground is taken as wet sand: the waves' phase runs on over it slowly,
// as the swash does.
constexpr float kThin = 0.12f;
// The most the water goes to and fro over its rise in the shallows (1 / tanh(k d) grows without
// end; past this a Gerstner wave loops over itself).
constexpr float kOrbitMost = 2.5f;
// How far a breaking crest is carried forward, over its height times its orbit's stretch.
constexpr float kLean = 0.7f;
// How deep (m) the swash's own rise and fall reaches out from the waterline (to 1/e).
constexpr float kSwashDeep = 0.15f;

float Hash(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12, h *= 0x297A2D39u, h ^= h >> 15;
    return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
}

// k of a wave of angular frequency `omega` over `d` m of water (omega^2 = g k tanh(k d)): Eckart's
// guess, then Newton.
float WaveNumber(float omega, float d, float g) {
    const float deep = omega * omega / g;
    float       k    = deep / std::sqrt(std::tanh(deep * d));
    for (int it = 0; it < 4; ++it) {
        const float t = std::tanh(k * d);
        k -= (g * k * t - omega * omega) / (g * t + g * k * d * (1.0f - t * t));
    }
    return k;
}
// The speed its energy goes at.
float GroupSpeed(float omega, float k, float d) {
    const float kd = std::min(k * d, 20.0f);
    return 0.5f * omega / k * (1.0f + 2.0f * kd / std::sinh(2.0f * kd));
}

// The phase over the grid from where it is held (|grad phi| = slow / spacing): fast sweeping, the
// Godunov update from the four corners in turn until nothing changes.
void Sweep(std::vector<double>& phi, const std::vector<char>& held, const std::vector<float>& slow, int C, int R) {
    const double inf = 1e30;
    for (int it = 0; it < 12; ++it) {
        double most = 0.0;
        for (int way = 0; way < 4; ++way) {
            for (int jj = 0; jj < R; ++jj) {
                const int j = (way & 2) ? R - 1 - jj : jj;
                for (int ii = 0; ii < C; ++ii) {
                    const int    i = (way & 1) ? C - 1 - ii : ii;
                    const size_t t = static_cast<size_t>(j * C + i);
                    if (held[t]) continue;
                    const double a = std::min(i > 0 ? phi[t - 1] : inf, i < C - 1 ? phi[t + 1] : inf);
                    const double b = std::min(j > 0 ? phi[t - static_cast<size_t>(C)] : inf, j < R - 1 ? phi[t + static_cast<size_t>(C)] : inf);
                    if (a >= inf && b >= inf) continue;
                    const double f = slow[t];
                    const double v = std::abs(a - b) >= f ? std::min(a, b) + f : 0.5 * (a + b + std::sqrt(2.0 * f * f - (a - b) * (a - b)));
                    if (v < phi[t]) {
                        most   = std::max(most, phi[t] >= inf ? 1.0 : phi[t] - v);
                        phi[t] = v;
                    }
                }
            }
        }
        if (most < 1e-6) break;
    }
}

// The ways round the wind a wind sea's waves go: cos^2s of half the angle off it (Longuet-Higgins,
// Mitsuyasu). `q` (0..1) picks one by its share.
float SpreadAngle(float s, float q) {
    constexpr int kSteps = 256;
    float         cdf[kSteps + 1];
    cdf[0] = 0.0f;
    for (int i = 0; i < kSteps; ++i) {
        const float a = -3.14159265f + kTwoPi * (static_cast<float>(i) + 0.5f) / kSteps;
        cdf[i + 1]    = cdf[i] + std::pow(std::cos(0.5f * a), 2.0f * s);
    }
    const float want = q * cdf[kSteps];
    int         i    = 0;
    while (i < kSteps - 1 && cdf[i + 1] < want) ++i;
    const float f = (want - cdf[i]) / std::max(cdf[i + 1] - cdf[i], 1e-12f);
    return -3.14159265f + kTwoPi * (static_cast<float>(i) + f) / kSteps;
}

// The old cap, for a floor that has not been shaped: a crest at most about 0.4 of the depth.
float Capped(const OceanWaves& o, glm::vec2 rest) {
    if (o.floor.Empty()) return 1.0f;
    const float depth = o.level - o.floor.At(rest.x, rest.y);
    if (depth <= 0.0f) return 0.0f;
    float sum = 0.0f;
    int   n   = 0;
    for (const OceanWave& w : o.waves)
        if (n++ < OceanWaves::kMaxWaves) sum += std::abs(w.height);
    if (sum <= 0.0f) return 1.0f;
    const float r = 0.4f * depth / sum;
    return r / std::pow(1.0f + r * r * r * r, 0.25f);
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

namespace {

// A place on the shore's grid: its cell (the first layer's texel at its corner) and where in the
// cell it is; each layer is then four reads away.
struct Spot {
    size_t at = 0, row = 0, layer = 0;
    float  u = 0.0f, v = 0.0f;
};
Spot SpotOf(const OceanShore& s, glm::vec2 p) {
    const float fx = std::clamp((p.x - s.corner.x) / s.spacing, 0.0f, static_cast<float>(s.columns - 1));
    const float fz = std::clamp((p.y - s.corner.y) / s.spacing, 0.0f, static_cast<float>(s.rows - 1));
    const int   i = std::min(static_cast<int>(fx), s.columns - 2), j = std::min(static_cast<int>(fz), s.rows - 2);
    Spot        c;
    c.u = fx - static_cast<float>(i), c.v = fz - static_cast<float>(j);
    c.at = static_cast<size_t>(j * s.columns + i), c.row = static_cast<size_t>(s.columns), c.layer = static_cast<size_t>(s.columns * s.rows);
    return c;
}
glm::vec4 Read(const OceanShore& s, const Spot& c, int layer) {
    const size_t     b = c.at + static_cast<size_t>(layer) * c.layer;
    const glm::vec4* t = s.texels.data();
    return glm::mix(glm::mix(t[b], t[b + 1], c.u), glm::mix(t[b + c.row], t[b + c.row + 1], c.u), c.v);
}

}  // namespace

glm::vec4 OceanShore::At(int layer, glm::vec2 p) const { return Read(*this, SpotOf(*this, p), layer); }

void OceanWaves::Derive(Derived* out, int& count) const {
    count = 0;
    for (const OceanWave& w : waves) {
        if (count >= kMaxWaves) break;
        if (w.length <= 0.0f || w.height == 0.0f) continue;
        Derived& d = out[count++];
        d.dir      = glm::length(w.dir) > 0.0f ? glm::normalize(w.dir) : glm::vec2(1.0f, 0.0f);
        d.k        = kTwoPi / w.length;
        d.omega    = std::sqrt(gravity * d.k);  // its period, from its length over deep water
        d.amp      = w.height;
        d.phase    = w.phase;
    }
}

float OceanWaves::Locals(const Derived* d, int n, glm::vec2 rest, Local* out, float* depthOut) const {
    if (!shore || shore->waves < n) {
        const float s = Capped(*this, rest);
        for (int i = 0; i < n; ++i) {
            Local& L = out[i];
            L.lag = 0.0f, L.amp = s * d[i].amp, L.k = d[i].dir * d[i].k, L.orbit = chop, L.lean = 0.0f;
            L.u = d[i].dir, L.kl = d[i].k, L.th0 = d[i].k * glm::dot(d[i].dir, rest) + d[i].phase;
        }
        if (depthOut) *depthOut = 1e9f;  // (deep: as before the shore was worked out)
        return 0.0f;
    }
    const Spot      c     = SpotOf(*shore, rest);
    const glm::vec4 all   = Read(*shore, c, shore->waves);  // set-up, breaking, depth, Hs
    const float     depth = std::max(all.z, kThin), most = std::max(chop, kOrbitMost);
    for (int i = 0; i < n; ++i) {
        const glm::vec4 s  = Read(*shore, c, i);
        Local&          L  = out[i];
        const float     kl = std::max(glm::length(glm::vec2(s.z, s.w)), 1e-5f);
        L.lag   = s.x;
        L.amp   = d[i].amp * s.y;
        L.k     = glm::vec2(s.z, s.w);
        L.orbit = std::min(chop / std::tanh(std::max(kl * depth, 1e-3f)), most);
        L.lean  = kLean * all.y * L.orbit;
        L.kl    = kl;
        L.u     = kl > 1e-5f ? L.k / kl : d[i].dir;
        L.th0   = d[i].k * glm::dot(d[i].dir, rest) + L.lag + d[i].phase;
    }
    if (depthOut) *depthOut = depth;
    return all.x;
}

namespace {

// Where the water from `rest` is, and (J) how the place moves with the rest place (dx/dx0 ..).
// The waves' locals L were read at `from`; their phases are carried on from there along their wave
// vectors (they change little over the metre or two the water goes to and fro).
glm::vec3 PointOf(const OceanWaves::Derived* d, const OceanWaves::Local* L, int n, float level, glm::vec2 from, glm::vec2 rest, float t, glm::mat2* J = nullptr) {
    glm::vec3       p{rest.x, level, rest.y};
    glm::mat2       j(1.0f);
    const glm::vec2 off = rest - from;
    for (int i = 0; i < n; ++i) {
        const float th = L[i].th0 + glm::dot(L[i].k, off) - d[i].omega * t;
        const float S = std::sin(th), C = std::cos(th), a = L[i].amp;
        const float side = a * (L[i].orbit * C + L[i].lean * S);
        p.x += side * L[i].u.x;
        p.z += side * L[i].u.y;
        p.y += a * S;
        if (J) {
            const float g = a * (-L[i].orbit * S + L[i].lean * C);
            j[0] += g * L[i].u * L[i].k.x;  // column 0: d(x, z)/dx0
            j[1] += g * L[i].u * L[i].k.y;
        }
    }
    if (J) *J = j;
    return p;
}

// The water's own velocity at `rest`, `count` depths under the surface, `h` m deep there.
void FlowsOf(const OceanWaves::Derived* d, const OceanWaves::Local* L, int n, float h, glm::vec2 from, glm::vec2 rest, float t, const float* depths, int count, glm::vec3* out) {
    for (int c = 0; c < count; ++c) out[c] = glm::vec3(0.0f);
    const glm::vec2 off = rest - from;
    for (int i = 0; i < n; ++i) {
        const float th = L[i].th0 + glm::dot(L[i].k, off) - d[i].omega * t;
        const float S = std::sin(th), C = std::cos(th), kl = L[i].kl;
        const float o = L[i].amp * d[i].omega, along = o * (L[i].orbit * S - L[i].lean * C), up = -o * C;
        // The orbits shrink going down: as e^-kz over deep water; over shallow ground the water goes
        // to and fro nearly as much at the bottom, and up and down less and less to nothing (cosh
        // and sinh of k (h - z) over those of k h, written with e^-x; past 2 k (h - z) = 20 the
        // bottom is as good as endlessly far).
        const float e3 = 2.0f * kl * h < 20.0f ? std::exp(-2.0f * kl * h) : 0.0f;
        for (int c = 0; c < count; ++c) {
            const float z  = std::clamp(depths[c], 0.0f, h);
            const float e1 = z > 0.0f ? std::exp(-kl * z) : 1.0f;
            const float e2 = 2.0f * kl * (h - z) < 20.0f ? std::exp(-2.0f * kl * (h - z)) : 0.0f;
            const float across = e1 * (1.0f + e2) / (1.0f + e3), down = e1 * (1.0f - e2) / std::max(1.0f - e3, 1e-6f);
            out[c] += glm::vec3(L[i].u.x * along * across, up * down, L[i].u.y * along * across);
        }
    }
}

// The surface's height over `at` (the water there is from a little off it, `rest`: it moves to and
// fro): Newton's steps on the water's sideways reach (halved where the face is near folding over).
// The waves' locals are read where the search starts and carried on from there, then once more
// where it ends (`from`) if that is over a quarter of the shore's grid away, for a last few steps.
float Solve(const OceanWaves& o, const OceanWaves::Derived* d, OceanWaves::Local* L, int n, glm::vec2 at, float t, glm::vec2& rest, glm::vec2& from, float* depth) {
    glm::vec2  x0 = at, best = at;
    float      up = o.Locals(d, n, at, L, depth), bestMiss = 1e30f, bestY = o.level;
    const bool  shoreOn = o.shore != nullptr;
    const float far2    = shoreOn ? 0.0625f * o.shore->spacing * o.shore->spacing : 0.0f;
    from = at;
    for (int it = 0; it < 10; ++it) {
        if (it == 6 && shoreOn) {
            const glm::vec2 moved = best - from;
            if (glm::dot(moved, moved) > far2) from = best, x0 = best, up = o.Locals(d, n, from, L, depth), bestMiss = 1e30f;
            else if (bestMiss < 1e-8f) break;
        }
        glm::mat2       J;
        const glm::vec3 p    = PointOf(d, L, n, o.level + up, from, x0, t, &J);
        const glm::vec2 miss = at - glm::vec2(p.x, p.z);
        const float     m2   = glm::dot(miss, miss);
        if (m2 < bestMiss) bestMiss = m2, best = x0, bestY = p.y;
        if ((m2 < 1e-8f && (!shoreOn || it >= 6)) || n == 0) break;  // (a tenth of a millimetre)
        if (m2 < 1e-8f) {
            it = 5;  // (on to the last read)
            continue;
        }
        const float det = J[0][0] * J[1][1] - J[1][0] * J[0][1];
        glm::vec2   step = miss;
        if (det > 0.15f) step = glm::inverse(J) * miss;
        else step *= 0.5f;
        x0 += step;
    }
    rest = best;
    return bestY;
}

}  // namespace

glm::vec3 OceanWaves::Point(glm::vec2 rest, float t) const {
    Derived d[kMaxWaves];
    Local   L[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    const float up = Locals(d, n, rest, L);
    return PointOf(d, L, n, level + up, rest, rest, t);
}

float OceanWaves::Height(glm::vec2 at, float t, glm::vec2* rest) const {
    Derived   d[kMaxWaves];
    Local     L[kMaxWaves];
    int       n = 0;
    glm::vec2 r, from;
    Derive(d, n);
    const float y = Solve(*this, d, L, n, at, t, r, from, nullptr);
    if (rest) *rest = r;
    return y;
}

float OceanWaves::Sample(glm::vec2 at, float t, const float* depths, int count, glm::vec3* flows, glm::vec2* rest) const {
    Derived   d[kMaxWaves];
    Local     L[kMaxWaves];
    int       n = 0;
    float     h = 1e9f;
    glm::vec2 r, from;
    Derive(d, n);
    const float y = Solve(*this, d, L, n, at, t, r, from, &h);
    FlowsOf(d, L, n, h, from, r, t, depths, count, flows);
    if (rest) *rest = r;
    return y;
}

void OceanWaves::Surface(glm::vec2 rest, float t, glm::vec3* normal, float* fold) const {
    Derived d[kMaxWaves];
    Local   L[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    Locals(d, n, rest, L);
    // The surface's two tangents along x and z at rest (dP/dx0, dP/dz0).
    glm::vec3 tx{1.0f, 0.0f, 0.0f}, tz{0.0f, 0.0f, 1.0f};
    for (int i = 0; i < n; ++i) {
        const float     th = L[i].th0 - d[i].omega * t;
        const float     S = std::sin(th), C = std::cos(th);
        const glm::vec2 u = L[i].u, k = L[i].k;
        const float     a = L[i].amp, g = a * (-L[i].orbit * S + L[i].lean * C);
        tx += glm::vec3(g * u.x * k.x, a * C * k.x, g * u.y * k.x);
        tz += glm::vec3(g * u.x * k.y, a * C * k.y, g * u.y * k.y);
    }
    if (normal) *normal = glm::normalize(glm::cross(tz, tx));
    if (fold) *fold = tx.x * tz.z - tx.z * tz.x;
}

glm::vec3 OceanWaves::Velocity(glm::vec2 rest, float t, float depth) const {
    glm::vec3 v;
    Velocities(rest, t, &depth, 1, &v);
    return v;
}

void OceanWaves::Velocities(glm::vec2 rest, float t, const float* depths, int count, glm::vec3* out) const {
    Derived d[kMaxWaves];
    Local   L[kMaxWaves];
    int     n = 0;
    float   h = 1e9f;
    Derive(d, n);
    Locals(d, n, rest, L, &h);
    FlowsOf(d, L, n, h, rest, rest, t, depths, count, out);
}

float OceanWaves::Shoal(glm::vec2 rest) const {
    if (!shore) return Capped(*this, rest);
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    if (shore->waves < n) return Capped(*this, rest);
    const Spot c    = SpotOf(*shore, rest);
    double     here = 0.0, deep = 0.0;
    for (int i = 0; i < n; ++i) {
        const float s = Read(*shore, c, i).y * d[i].amp;
        here += s * s, deep += d[i].amp * d[i].amp;
    }
    return deep > 0.0 ? static_cast<float>(std::sqrt(here / deep)) : 1.0f;
}

float OceanWaves::Reach() const {
    float sum = 0.0f;
    int   n   = 0;
    for (const OceanWave& w : waves)
        if (n++ < kMaxWaves) sum += std::abs(w.height);
    return shore ? std::max(sum, shore->reach) : sum;
}

float OceanWaves::ReachAt(glm::vec2 rest) const {
    Derived d[kMaxWaves];
    int     n = 0;
    Derive(d, n);
    if (!shore || shore->waves < n) {
        float sum = 0.0f;
        for (int i = 0; i < n; ++i) sum += std::abs(d[i].amp);
        return sum * Capped(*this, rest);
    }
    const Spot c   = SpotOf(*shore, rest);
    float      sum = Read(*shore, c, shore->waves).x;
    for (int i = 0; i < n; ++i) sum += std::abs(d[i].amp * Read(*shore, c, i).y);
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

OceanWaves OceanWaves::Felt(int count) const {
    OceanWaves o = *this;
    if (static_cast<int>(o.waves.size()) > count) o.waves.resize(static_cast<size_t>(std::max(count, 0)));
    return o;
}

void OceanWaves::Shape() {
    shore.reset();
    if (floor.Empty() || floor.heights->size() < static_cast<size_t>(floor.columns * floor.rows)) return;
    const auto t0 = std::chrono::steady_clock::now();
    Derived    d[kMaxWaves];
    int        n = 0;
    Derive(d, n);
    auto s     = std::make_shared<OceanShore>();
    s->corner  = floor.corner, s->spacing = floor.spacing, s->columns = floor.columns, s->rows = floor.rows, s->waves = n;
    const int    C = s->columns, R = s->rows;
    const size_t N = static_cast<size_t>(C * R);
    const float  h = s->spacing, g = gravity;
    s->texels.assign(N * static_cast<size_t>(n + 1), glm::vec4(0.0f));
    std::vector<float> depth(N);
    for (size_t t = 0; t < N; ++t) depth[t] = level - (*floor.heights)[t];
    auto place = [&](int i, int j) { return floor.corner + h * glm::vec2(static_cast<float>(i), static_cast<float>(j)); };

    // ---- Each wave: its phase over the grid from the edges it comes in by (as over deep water
    // there), its wave vector, and how much higher it gets as its energy slows down ----
    std::vector<double> phi(N);
    std::vector<char>   held(N);
    std::vector<float>  slow(N);
    for (int w = 0; w < n; ++w) {
        const float     om = d[w].omega, k0 = d[w].k;
        const glm::vec2 dir = d[w].dir;
        for (size_t t = 0; t < N; ++t) slow[t] = WaveNumber(om, std::max(depth[t], kThin), g) * h;
        std::fill(phi.begin(), phi.end(), 1e30);
        std::fill(held.begin(), held.end(), char(0));
        for (int j = 0; j < R; ++j)
            for (int i = 0; i < C; ++i) {
                if (i > 0 && i < C - 1 && j > 0 && j < R - 1) continue;
                const bool in = (i == 0 && dir.x > 0.05f) || (i == C - 1 && dir.x < -0.05f) || (j == 0 && dir.y > 0.05f) || (j == R - 1 && dir.y < -0.05f);
                if (!in) continue;
                const size_t t = static_cast<size_t>(j * C + i);
                held[t] = 1, phi[t] = k0 * glm::dot(dir, place(i, j));
            }
        Sweep(phi, held, slow, C, R);
        const float cg0 = GroupSpeed(om, k0, 1e9f);
        for (int j = 0; j < R; ++j)
            for (int i = 0; i < C; ++i) {
                const size_t t  = static_cast<size_t>(j * C + i);
                const float  kl = slow[t] / h;
                glm::vec4&   e  = s->texels[static_cast<size_t>(w) * N + t];
                const float  ks = std::sqrt(cg0 / GroupSpeed(om, kl, std::max(depth[t], kThin)));
                if (phi[t] >= 1e29) {  // (not reached: as over deep water)
                    e = glm::vec4(0.0f, ks, dir * kl);
                    continue;
                }
                auto at = [&](int a, int b) {
                    const double v = phi[static_cast<size_t>(b * C + a)];
                    return v >= 1e29 ? phi[t] : v;
                };
                const int    i0 = std::max(i - 1, 0), i1 = std::min(i + 1, C - 1), j0 = std::max(j - 1, 0), j1 = std::min(j + 1, R - 1);
                const double gx = (at(i1, j) - at(i0, j)) / (h * (i1 - i0)), gz = (at(i, j1) - at(i, j0)) / (h * (j1 - j0));
                glm::vec2    k  = glm::vec2(static_cast<float>(gx), static_cast<float>(gz));
                k               = glm::length(k) > 1e-6f ? glm::normalize(k) * kl : dir * kl;
                e = glm::vec4(static_cast<float>(phi[t] - static_cast<double>(k0) * glm::dot(dir, place(i, j))), ks, k);
            }
    }

    // ---- Breaking: where the waves grown coming in are more than the depth holds, cut down to it,
    // the short ones first; at the waterline they run on up the sand (the swash), round a raised
    // mean level ----
    // The sea's own numbers out in deep water, as Stockdon et al. (2006) take them for a beach: its
    // significant height and the length of its highest wave.
    double m0 = 0.0;
    int    peak = 0;
    for (int w = 0; w < n; ++w) {
        m0 += 0.5 * d[w].amp * d[w].amp;
        if (d[w].amp > d[peak].amp) peak = w;
    }
    const float H0 = 4.0f * static_cast<float>(std::sqrt(m0)), L0 = n > 0 ? kTwoPi / d[peak].k : 1.0f, HL = std::sqrt(H0 * L0);
    std::vector<float> grown(static_cast<size_t>(n));
    for (int j = 0; j < R; ++j)
        for (int i = 0; i < C; ++i) {
            const size_t t   = static_cast<size_t>(j * C + i);
            const float  dep = depth[t];
            // The ground's slope there (the beach's, for Stockdon's fits).
            auto ground = [&](int a, int b) { return (*floor.heights)[static_cast<size_t>(std::clamp(b, 0, R - 1) * C + std::clamp(a, 0, C - 1))]; };
            const float sx = (ground(i + 1, j) - ground(i - 1, j)) / (2.0f * h), sz = (ground(i, j + 1) - ground(i, j - 1)) / (2.0f * h);
            const float beta  = std::clamp(std::sqrt(sx * sx + sz * sz), 0.02f, 0.2f);
            const float swash = HL * std::sqrt(0.563f * beta * beta + 0.004f);  // significant (Stockdon)
            const float rise  = 0.35f * beta * HL;                              // the set-up at the waterline
            // What the depth holds: in the surf the significant height over the depth is about
            // 0.19 + 1.05 b / (k h) (Raubenheimer et al. 1996, k the peak's there), never past
            // kSurf; at the waterline, the swash.
            const float wet   = std::max(dep, 0.0f);
            const float kp    = WaveNumber(d[peak].omega, std::max(dep, kThin), g);
            const float gamma = std::min(0.19f + 1.05f * beta / std::max(kp * std::max(dep, kThin), 1e-3f), kSurf);
            const float holds = gamma * wet + swash * std::exp(-wet / kSwashDeep);
            double      sum   = 0.0;
            for (int w = 0; w < n; ++w) {
                grown[static_cast<size_t>(w)] = d[w].amp * s->texels[static_cast<size_t>(w) * N + t].y;
                sum += 0.5 * grown[static_cast<size_t>(w)] * grown[static_cast<size_t>(w)];
            }
            const float Hs = 4.0f * static_cast<float>(std::sqrt(sum));
            float       B = 1.0f, breaking = 0.0f;
            auto        cutTo = [&](float b) {
                double e = 0.0;
                for (int w = 0; w < n; ++w) {
                    const float f = grown[static_cast<size_t>(w)] * std::pow(b, std::max(1.0f, d[w].omega / d[peak].omega));
                    e += 0.5 * f * f;
                }
                return 4.0f * static_cast<float>(std::sqrt(e));
            };
            if (Hs > holds && Hs > 0.0f) {
                float lo = 0.0f, hi = 1.0f;
                for (int it = 0; it < 30; ++it) (cutTo(0.5f * (lo + hi)) > holds ? hi : lo) = 0.5f * (lo + hi);
                B        = 0.5f * (lo + hi);
                breaking = 1.0f - holds / Hs;
            }
            for (int w = 0; w < n; ++w) s->texels[static_cast<size_t>(w) * N + t].y *= std::pow(B, std::max(1.0f, d[w].omega / d[peak].omega));
            // The set-up: none until the waves break (where the depth holds the deep sea's height),
            // growing to the waterline's.
            const float from = H0 / kSurf, up = rise * std::clamp(1.0f - dep / std::max(from, 1e-3f), 0.0f, 1.0f);
            s->texels[static_cast<size_t>(n) * N + t] = glm::vec4(up, breaking, dep, std::min(Hs, holds));
            float most = up;
            for (int w = 0; w < n; ++w) most += std::abs(d[w].amp * s->texels[static_cast<size_t>(w) * N + t].y);
            s->reach = std::max(s->reach, most);
        }
    s->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    shore = s;
}

OceanWaves OceanWaves::FromWind(float speed, glm::vec2 way, uint32_t seed) {
    OceanWaves o;
    const float U  = std::max(speed, 0.5f);
    const float g  = o.gravity;
    const glm::vec2 wind = glm::length(way) > 0.0f ? glm::normalize(way) : glm::vec2(1.0f, 0.0f);
    // Pierson-Moskowitz: S(w) = a g^2 / w^5 exp(-1.25 (wp / w)^4), its peak at wp = 0.877 g / U.
    // Round the peak (0.7 to 2 wp, nine tenths of the energy) each wave takes an equal share of it,
    // so that no few of them make the sea (with a few big ones it looks like itself again a few
    // lengths on); the tail (2 to 4 wp: short, steep, low) in bands of equal width on a log scale.
    // Each at a period drawn from inside its band: no two of them in a simple ratio, so the sea
    // never comes back to a moment it was in.
    const float wp = 0.877f * g / U, alpha = 0.0081f;
    const int   n = kMaxWaves, nTail = 10, nCore = n - nTail;
    auto        S = [&](float w) { return alpha * g * g / std::pow(w, 5.0f) * std::exp(-1.25f * std::pow(wp / w, 4.0f)); };
    // The core's energy from 0.7 wp up, on a fine scale (to find its bands' edges).
    constexpr int kFine = 2048;
    const float   c0 = 0.7f * wp, c1 = 2.0f * wp, t1 = 4.0f * wp;
    std::vector<double> E(kFine + 1, 0.0);
    for (int f = 0; f < kFine; ++f) {
        const float a = c0 + (c1 - c0) * f / kFine, b = c0 + (c1 - c0) * (f + 1) / kFine;
        E[static_cast<size_t>(f + 1)] = E[static_cast<size_t>(f)] + S(0.5f * (a + b)) * (b - a);
    }
    auto coreAt = [&](double share) {  // the frequency below which `share` of the core's energy is
        const double want = share * E[kFine];
        const size_t f    = static_cast<size_t>(std::upper_bound(E.begin(), E.end(), want) - E.begin());
        const size_t i    = std::clamp<size_t>(f, 1, kFine) - 1;
        const double part = (want - E[i]) / std::max(E[i + 1] - E[i], 1e-30);
        return c0 + (c1 - c0) * static_cast<float>((static_cast<double>(i) + part) / kFine);
    };
    for (int i = 0; i < n; ++i) {
        float w, w0, w1, energy;
        if (i < nCore) {
            w0     = coreAt(static_cast<double>(i) / nCore), w1 = coreAt(static_cast<double>(i + 1) / nCore);
            w      = coreAt((i + 0.15 + 0.7 * Hash(seed, 3u * i)) / nCore);
            energy = static_cast<float>(E[kFine] / nCore);
        } else {
            const int j = i - nCore;
            w0     = c1 * std::pow(t1 / c1, static_cast<float>(j) / nTail), w1 = c1 * std::pow(t1 / c1, static_cast<float>(j + 1) / nTail);
            w      = w0 + (w1 - w0) * (0.15f + 0.7f * Hash(seed, 3u * i));
            energy = S(std::sqrt(w0 * w1)) * (w1 - w0);
        }
        OceanWave wave;
        wave.height = std::sqrt(2.0f * energy);
        wave.length = kTwoPi * g / (w * w);
        // Its way round the wind: the spread narrowest at the peak (s 10), wider either side
        // (Mitsuyasu et al. 1975). Four neighbours share the spread: each takes a quarter of it, in
        // an order of their own, so that no side of the wind goes short.
        const float s     = std::max(10.0f * (w < wp ? std::pow(w / wp, 5.0f) : std::pow(w / wp, -2.5f)), 0.6f);
        const int   group = i / 4, slot = (i + static_cast<int>(Hash(seed, 1000u + group) * 4.0f)) % 4;
        const float ang   = SpreadAngle(s, (static_cast<float>(slot) + Hash(seed, 3u * i + 1u)) / 4.0f);
        wave.dir   = glm::vec2(std::cos(ang) * wind.x - std::sin(ang) * wind.y, std::sin(ang) * wind.x + std::cos(ang) * wind.y);
        wave.phase = kTwoPi * Hash(seed, 3u * i + 2u);
        o.waves.push_back(wave);
    }
    // The highest first, of the same height the longest (what floating bodies feel first, Felt).
    std::stable_sort(o.waves.begin(), o.waves.end(), [](const OceanWave& a, const OceanWave& b) {
        if (a.height != b.height) return a.height > b.height;
        return a.length > b.length;
    });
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
