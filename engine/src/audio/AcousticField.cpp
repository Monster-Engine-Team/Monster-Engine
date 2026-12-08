#include "engine/audio/AcousticField.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <queue>
#include <thread>

namespace se::acoustics {
namespace {

constexpr float kSpeed = 343.0f;
constexpr float kPi    = 3.14159265f;
constexpr float kEarly = 0.08f;   // s: reflections sooner than this are the early ones
constexpr float kOpen  = 40.0f;   // m: a way that meets nothing this near is open
constexpr float kLift  = 0.01f;   // m off a surface, for a ray to start from it

// xorshift64*: one a probe, the same probe giving the same rays every bake.
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {
        if (s == 0) s = 1;
    }
    uint32_t Next() {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        return static_cast<uint32_t>((s * 0x2545F4914F6CDD1Dull) >> 32);
    }
    float Unit() { return static_cast<float>(Next() >> 8) * (1.0f / 16777216.0f); }
};

// Two unit vectors square to `n` and to each other (Duff et al. 2017).
void Basis(const glm::vec3& n, glm::vec3& t, glm::vec3& b) {
    const float sign = std::copysign(1.0f, n.z);
    const float a    = -1.0f / (sign + n.z);
    const float c    = n.x * n.y * a;
    t                = {1.0f + sign * n.x * n.x * a, sign * c, -sign * n.x};
    b                = {c, sign + n.y * n.y * a, -n.y};
}

// A way off a surface, more of them straight out than along it (Lambert).
glm::vec3 Diffuse(const glm::vec3& n, Rng& rng) {
    glm::vec3 t, b;
    Basis(n, t, b);
    const float phi = 2.0f * kPi * rng.Unit(), r2 = rng.Unit(), r = std::sqrt(r2);
    return glm::normalize(t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + n * std::sqrt(std::max(0.0f, 1.0f - r2)));
}

// The i-th of n ways round a sphere, evenly (a Fibonacci spiral, its start shifted by `jitter` and
// turned by `spin`).
glm::vec3 Sphere(int i, int n, float jitter, float spin) {
    const float y   = 1.0f - 2.0f * (static_cast<float>(i) + jitter) / static_cast<float>(n);
    const float r   = std::sqrt(std::max(0.0f, 1.0f - y * y));
    const float phi = static_cast<float>(i) * 2.39996323f + spin;
    return {r * std::cos(phi), y, r * std::sin(phi)};
}

template <class F>
void ParallelFor(int count, int threads, F&& f) {
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const int      n  = std::max(1, std::min(threads > 0 ? threads : static_cast<int>(hw), count));
    std::atomic<int> next{0};
    auto             work = [&] {
        for (int i; (i = next.fetch_add(1)) < count;) f(i);
    };
    if (n == 1) return work();
    std::vector<std::thread> pool;
    for (int t = 1; t < n; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

// What a metre of air takes from each band's energy, in nepers.
struct Air {
    float np[kBands];
    Air() {
        for (int b = 0; b < kBands; ++b) np[b] = AirAbsorptionDbPerMetre(kBandHz[b]) * 0.230258509f;  // (ln 10 / 10)
    }
};
const Air& AirNp() {
    static const Air a;
    return a;
}

bool Clear(const RayFn& ray, const glm::vec3& a, const glm::vec3& b) {
    const glm::vec3 d = b - a;
    const float     L = glm::length(d);
    Hit             h;
    return L < 1e-4f || !ray(a, d / L, L, -1, h);
}

// The floors in a column at (x, z), top to bottom: where a probe goes over each one a person could
// stand on (level, a stride wide, room for a head over it, not inside anything).
void ColumnProbes(const RayFn& ray, const BakeSettings& s, float x, float z, std::vector<glm::vec3>& out) {
    const glm::vec3 down(0.0f, -1.0f, 0.0f), up(0.0f, 1.0f, 0.0f);
    float           top = s.max.y, above = s.max.y;  // where the last floor met was (the sky over the first)
    for (int floor = 0; floor < 16 && top > s.min.y; ++floor) {
        Hit h;
        if (!ray({x, top, z}, down, top - s.min.y, -1, h)) break;
        const glm::vec3 p(x, top - h.distance, z);
        bool            ok = h.normal.y > 0.7f;
        if (ok && floor > 0) {
            // Under something: there must be a ceiling over this floor (from inside a wall or a
            // slab, a ray up meets nothing: it does not see the faces of what it starts in), with
            // room under it, and under the floor above (a slab has some thickness: a ceiling met
            // as high as that floor was the underside of something on top of the solid the ray
            // started in, a block on a roof).
            Hit c;
            ok = ray(p + up * kLift, up, above - p.y, -1, c) && c.normal.y < -0.3f && c.distance > s.height + 0.15f &&
                 p.y + kLift + c.distance < above - 0.02f;
        }
        for (int k = 0; ok && k < 4; ++k) {
            const glm::vec3 side = p + glm::vec3(k == 0 ? 0.35f : k == 1 ? -0.35f : 0.0f, 0.5f, k == 2 ? 0.35f : k == 3 ? -0.35f : 0.0f);
            Hit             f;
            ok = ray(side, down, 1.0f, -1, f) && std::abs(side.y - f.distance - p.y) < 0.3f;
        }
        if (ok) out.push_back(p + up * s.height);
        above = p.y;
        top   = p.y - 0.05f;
    }
}

// What comes back to a probe from its own sound (see the header).
void Trace(Probe& P, const RayFn& ray, const BakeSettings& s, uint32_t index) {
    const Air&  air = AirNp();
    Rng         rng(static_cast<uint64_t>(s.seed) * 7919u + index);
    double      early[kBands] = {}, late[kBands] = {}, rest[kBands] = {}, kept[kBands] = {};
    glm::dvec3  earlyV(0.0), lateV(0.0);
    double      earlyW = 0.0, path = 0.0, cube = 0.0;
    int         hits = 0, escapes = 0, firstHits = 0, level = 0, levelOpen = 0, ended = 0;
    float       firstDelay = std::numeric_limits<float>::max(), echoLevel = 0.0f, echoDelay = 0.0f;
    const float spin = 2.0f * kPi * rng.Unit(), maxLength = s.duration * kSpeed, share = 1.0f / static_cast<float>(s.rays);

    for (int r = 0; r < s.rays; ++r) {
        glm::vec3 dir = Sphere(r, s.rays, rng.Unit(), spin), pos = P.pos;
        float     e[kBands] = {share, share, share}, length = 0.0f;
        bool      gone = false;
        int       b    = 0;
        for (; b < s.bounces; ++b) {
            Hit h;
            if (!ray(pos, dir, s.reach, -1, h)) {
                ++escapes, gone = true;
                if (b == 0 && dir.y > 0.0f) ++level, ++levelOpen;
                break;
            }
            const float seg = h.distance;
            glm::vec3   n   = h.normal;
            if (glm::dot(n, dir) > 0.0f) n = -n;
            const Material& m = MaterialAt(h.material);
            if (b == 0) {
                cube += double(seg) * seg * seg, ++firstHits;
                if (dir.y > 0.0f) ++level, levelOpen += seg >= kOpen ? 1 : 0;
                // A wall met square on, far enough to be heard apart (50 ms there and back): its
                // mirror image is an echo, (1 - absorption) / (2 d)^2 against the sound a metre
                // off. The loudest is kept (a facade across the street, a cliff).
                if (seg * 2.0f >= 0.05f * kSpeed && glm::dot(-dir, n) > 0.966f) {
                    const float level2 = (1.0f - m.absorption[kMid]) * std::exp(-air.np[kMid] * 2.0f * seg) / (4.0f * seg * seg);
                    if (level2 > echoLevel) echoLevel = level2, echoDelay = 2.0f * seg / kSpeed;
                }
            }
            ++hits, path += seg, length += seg;
            const glm::vec3 at = pos + dir * seg;
            for (int k = 0; k < kBands; ++k) {
                const float a = std::clamp(m.absorption[k], 0.0f, 0.9999f);
                e[k] *= std::exp(-air.np[k] * seg) * (1.0f - a);
                kept[k] += 1.0 - a;
            }
            if (length > maxLength) break;
            // The diffuse rain: what this bounce sends straight back to the probe, if nothing is
            // between. A surface sending as Lambert's law, its intensity at the probe against the
            // probe's own sound a metre off (1 / 4 pi of the energy) is 4 e cos / d^2.
            const glm::vec3 lift = at + n * kLift, toP = P.pos - lift;
            const float     d    = glm::length(toP);
            const float     cosOut = d > 1e-4f ? glm::dot(n, toP / d) : 0.0f;
            if (cosOut > 0.0f) {
                Hit block;
                if (!ray(lift, toP / d, d, -1, block)) {
                    const float t = (length + d) / kSpeed;
                    const float g = 4.0f * cosOut / std::max(d * d, 0.25f);
                    const glm::vec3 from = -toP / d;  // where it comes from, seen from the probe
                    float c[kBands];
                    for (int k = 0; k < kBands; ++k) c[k] = e[k] * g * std::exp(-air.np[k] * d);
                    for (int k = 0; k < kBands; ++k) (t < kEarly ? early : late)[k] += c[k];
                    if (t < kEarly) earlyV += glm::dvec3(from) * double(c[kMid]), earlyW += c[kMid];
                    else lateV += glm::dvec3(from) * double(c[kMid]);
                    if (b == 0) firstDelay = std::min(firstDelay, t);
                }
            }
            if (std::max({e[0], e[1], e[2]}) < share * 1e-7f) {
                gone = true;
                break;
            }
            dir = rng.Unit() < m.scattering ? Diffuse(n, rng) : glm::reflect(dir, n);
            pos = lift;
        }
        if (!gone) {
            ++ended;
            for (int k = 0; k < kBands; ++k) rest[k] += e[k];
        }
    }

    // How fast it dies away: each way between surfaces ends at one (taking its absorption) or in
    // the open (taking all); the air on the way. As Eyring's room, from the rays' own room: what a
    // bounce keeps on average (the energy's mean; the mean of its logarithm, Millington's, makes a
    // room with one soft floor far deader than it sounds).
    const double segs     = double(hits + escapes);
    const double pEscape  = segs > 0.0 ? escapes / segs : 1.0;
    const double meanFree = hits > 0 ? path / hits : s.reach;
    double       rate[kBands];  // nepers of energy a metre
    for (int k = 0; k < kBands; ++k) {
        const double perBounce = (1.0 - pEscape) * (hits > 0 ? kept[k] / hits : 0.0);
        rate[k]                = -std::log(std::max(perBounce, 1e-6)) / meanFree + air.np[k];
        P.t60[k]               = static_cast<float>(std::clamp(13.8155 / (rate[k] * kSpeed), 0.05, 20.0));
    }
    // The rays stopped while still carrying sound: that goes on ringing. A diffuse field of energy E
    // in a room of volume V dying at `rate` gives the probe 4 pi E / (rate V) (its intensity summed
    // over time, against the sound a metre off).
    if (ended > 0 && firstHits * 2 > s.rays) {
        const double V = 4.18879 * cube / firstHits;
        for (int k = 0; k < kBands; ++k) late[k] += 4.0 * kPi * rest[k] / (rate[k] * std::max(V, 1.0));
    }
    for (int k = 0; k < kBands; ++k) P.early[k] = static_cast<float>(early[k]), P.late[k] = static_cast<float>(late[k]);
    // (Where the late sound comes from: its tail, from everywhere, counted in the length.)
    P.earlyDir   = earlyW > 0.0 ? glm::vec3(earlyV / earlyW) : glm::vec3(0.0f);
    P.lateDir    = late[kMid] > 0.0 ? glm::vec3(lateV / late[kMid]) : glm::vec3(0.0f);
    P.open       = level > 0 ? static_cast<float>(levelOpen) / static_cast<float>(level) : 0.0f;
    P.firstDelay = firstDelay < s.duration ? firstDelay : 0.0f;
    P.meanFree   = static_cast<float>(meanFree);
    // An echo stands apart only in the open; in a room it is part of the reverberation.
    const bool apart = P.open > 0.3f && echoLevel > 0.0f;
    P.echoDelay      = apart ? echoDelay : 0.0f;
    P.echoLevel      = apart ? echoLevel : 0.0f;
}

constexpr char     kMagic[4] = {'S', 'E', 'A', 'F'};
constexpr uint32_t kVersion  = 2;
struct FileHead {
    char         magic[4];
    uint32_t     version, probeSize, linkSize, probes, links;
    uint64_t     key;
    BakeSettings settings;
};

}  // namespace

Field Field::Bake(const RayFn& ray, const BakeSettings& settings, std::string* report) {
    const auto start = std::chrono::steady_clock::now();
    Field      f;
    f.settings_     = settings;
    BakeSettings& s = f.settings_;
    s.spacing       = std::max(s.spacing, 0.25f);
    s.rays          = std::max(s.rays, 16);
    s.bounces       = std::max(s.bounces, 1);
    s.duration      = std::max(s.duration, 0.1f);

    // The probes, column by column.
    const int nx = std::max(1, static_cast<int>(std::ceil((s.max.x - s.min.x) / s.spacing)));
    const int nz = std::max(1, static_cast<int>(std::ceil((s.max.z - s.min.z) / s.spacing)));
    std::vector<std::vector<glm::vec3>> columns(static_cast<size_t>(nx) * nz);
    ParallelFor(nx * nz, s.threads, [&](int c) {
        const int ix = c % nx, iz = c / nx;
        ColumnProbes(ray, s, s.min.x + (ix + 0.5f) * s.spacing, s.min.z + (iz + 0.5f) * s.spacing, columns[static_cast<size_t>(c)]);
    });
    // More than maxProbes: the columns nearest the focus are kept (in their own order).
    size_t total = 0;
    for (const auto& column : columns) total += column.size();
    const bool capped = total > static_cast<size_t>(std::max(s.maxProbes, 0));
    if (capped) {
        std::vector<int> byDistance(columns.size());
        for (size_t c = 0; c < columns.size(); ++c) byDistance[c] = static_cast<int>(c);
        auto away = [&](int c) {
            const float dx = s.min.x + (static_cast<float>(c % nx) + 0.5f) * s.spacing - s.focus.x, dz = s.min.z + (static_cast<float>(c / nx) + 0.5f) * s.spacing - s.focus.z;
            return dx * dx + dz * dz;
        };
        std::stable_sort(byDistance.begin(), byDistance.end(), [&](int a, int b) { return away(a) < away(b); });
        const size_t most = static_cast<size_t>(std::max(s.maxProbes, 0));
        size_t       kept = 0;
        for (int c : byDistance) {
            auto& column = columns[static_cast<size_t>(c)];
            column.resize(std::min(column.size(), most - kept));  // (the last one kept: its top floors)
            kept += column.size();
        }
    }
    for (const auto& column : columns)
        for (const glm::vec3& p : column) {
            Probe probe;
            probe.pos = p;
            f.probes_.push_back(probe);
        }
    f.Index();

    // What each hears of itself.
    const int count = static_cast<int>(f.probes_.size());
    ParallelFor(count, s.threads, [&](int i) { Trace(f.probes_[static_cast<size_t>(i)], ray, s, static_cast<uint32_t>(i)); });

    // Which see which: the nearest in reach, up to maxLinks each, both ways.
    std::vector<std::vector<uint32_t>> sees(static_cast<size_t>(count));
    ParallelFor(count, s.threads, [&](int i) {
        const glm::vec3 p    = f.probes_[static_cast<size_t>(i)].pos;
        const auto      close = f.Nearest(p, std::numeric_limits<int>::max(), s.linkRange);
        for (uint32_t j : close) {
            if (static_cast<int>(j) == i) continue;
            if (Clear(ray, p, f.probes_[j].pos)) sees[static_cast<size_t>(i)].push_back(j);
            if (static_cast<int>(sees[static_cast<size_t>(i)].size()) >= s.maxLinks) break;
        }
    });
    std::vector<std::vector<uint32_t>> both(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        for (uint32_t j : sees[static_cast<size_t>(i)]) both[static_cast<size_t>(i)].push_back(j), both[j].push_back(static_cast<uint32_t>(i));
    for (int i = 0; i < count; ++i) {
        auto& b = both[static_cast<size_t>(i)];
        std::sort(b.begin(), b.end());
        b.erase(std::unique(b.begin(), b.end()), b.end());
        Probe& p    = f.probes_[static_cast<size_t>(i)];
        p.firstLink = static_cast<uint32_t>(f.links_.size());
        p.links     = static_cast<uint32_t>(b.size());
        for (uint32_t j : b) f.links_.push_back({j, glm::distance(p.pos, f.probes_[j].pos)});
    }

    if (report) {
        char line[256];
        std::snprintf(line, sizeof line, "acoustics: %d probes%s, %zu links, %d rays x %d bounces, %.1f s", count, capped ? " (capped)" : "", f.links_.size() / 2,
                      s.rays, s.bounces, std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count());
        *report = line;
    }
    return f;
}

bool Field::Save(const std::string& path, uint64_t key) const {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    FileHead head{};
    std::memcpy(head.magic, kMagic, 4);
    head.version = kVersion, head.probeSize = sizeof(Probe), head.linkSize = sizeof(Link);
    head.probes = static_cast<uint32_t>(probes_.size()), head.links = static_cast<uint32_t>(links_.size());
    head.key = key, head.settings = settings_;
    bool ok = std::fwrite(&head, sizeof head, 1, file) == 1;
    ok      = ok && (probes_.empty() || std::fwrite(probes_.data(), sizeof(Probe), probes_.size(), file) == probes_.size());
    ok      = ok && (links_.empty() || std::fwrite(links_.data(), sizeof(Link), links_.size(), file) == links_.size());
    return std::fclose(file) == 0 && ok;
}

bool Field::Load(const std::string& path, uint64_t key) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    FileHead head{};
    bool     ok = std::fread(&head, sizeof head, 1, file) == 1 && std::memcmp(head.magic, kMagic, 4) == 0 && head.version == kVersion &&
              head.probeSize == sizeof(Probe) && head.linkSize == sizeof(Link) && head.key == key;
    std::vector<Probe> probes(ok ? head.probes : 0);
    std::vector<Link>  links(ok ? head.links : 0);
    ok = ok && (probes.empty() || std::fread(probes.data(), sizeof(Probe), probes.size(), file) == probes.size());
    ok = ok && (links.empty() || std::fread(links.data(), sizeof(Link), links.size(), file) == links.size());
    std::fclose(file);
    if (!ok) return false;
    for (const Probe& p : probes)
        if (static_cast<size_t>(p.firstLink) + p.links > links.size()) return false;
    for (const Link& l : links)
        if (l.to >= probes.size()) return false;
    probes_ = std::move(probes), links_ = std::move(links), settings_ = head.settings;
    Index();
    return true;
}

void Field::Index() {
    grid_.clear();
    cell_ = std::max(settings_.spacing, 0.25f);
    if (probes_.empty()) return;
    glm::ivec2 lo(std::numeric_limits<int>::max()), hi(std::numeric_limits<int>::min());
    for (const Probe& p : probes_) {
        const glm::ivec2 c(static_cast<int>(std::floor(p.pos.x / cell_)), static_cast<int>(std::floor(p.pos.z / cell_)));
        lo = glm::min(lo, c), hi = glm::max(hi, c);
    }
    gridMin_  = lo;
    gridSize_ = hi - lo + glm::ivec2(1);
    grid_.assign(static_cast<size_t>(gridSize_.x) * gridSize_.y, {});
    for (uint32_t i = 0; i < probes_.size(); ++i) {
        const glm::ivec2 c = glm::ivec2(static_cast<int>(std::floor(probes_[i].pos.x / cell_)), static_cast<int>(std::floor(probes_[i].pos.z / cell_))) - gridMin_;
        grid_[static_cast<size_t>(c.y) * gridSize_.x + c.x].push_back(i);
    }
}

std::vector<uint32_t> Field::Nearest(const glm::vec3& at, int k, float within) const {
    std::vector<std::pair<float, uint32_t>> found;
    if (grid_.empty() || k <= 0) return {};
    const glm::ivec2 c = glm::ivec2(static_cast<int>(std::floor(at.x / cell_)), static_cast<int>(std::floor(at.z / cell_))) - gridMin_;
    // (Rings of cells out from `at`'s; the grid's far side is the most there is.)
    const int span    = std::max({std::abs(c.x), std::abs(c.y), std::abs(c.x - gridSize_.x), std::abs(c.y - gridSize_.y)}) + 1;
    const int maxRing = std::min(span, within >= 1e8f ? span : static_cast<int>(std::ceil(within / cell_)) + 1);
    for (int ring = 0; ring <= maxRing; ++ring) {
        for (int z = c.y - ring; z <= c.y + ring; ++z) {
            if (z < 0 || z >= gridSize_.y) continue;
            const bool edge = z == c.y - ring || z == c.y + ring;
            for (int x = c.x - ring; x <= c.x + ring; x += edge ? 1 : 2 * std::max(ring, 1)) {
                if (x < 0 || x >= gridSize_.x) continue;
                for (uint32_t i : grid_[static_cast<size_t>(z) * gridSize_.x + x]) {
                    const float d = glm::distance(probes_[i].pos, at);
                    if (d <= within) found.push_back({d, i});
                }
            }
        }
        // A further ring holds nothing nearer (in x and z) than this.
        if (static_cast<int>(found.size()) >= k) {
            std::nth_element(found.begin(), found.begin() + (k - 1), found.end());
            if (found[static_cast<size_t>(k - 1)].first <= static_cast<float>(ring) * cell_) break;
        }
    }
    std::sort(found.begin(), found.end());
    if (static_cast<int>(found.size()) > k) found.resize(static_cast<size_t>(k));
    std::vector<uint32_t> out;
    out.reserve(found.size());
    for (const auto& f : found) out.push_back(f.second);
    return out;
}

std::vector<Field::Near> Field::Around(const glm::vec3& at, const RayFn& ray, int k) const {
    std::vector<Near> out;
    if (probes_.empty()) return out;
    for (uint32_t i : Nearest(at, std::max(4 * k, 8), 4.0f * cell_)) {
        const float d = glm::distance(probes_[i].pos, at);
        if (!Clear(ray, at, probes_[i].pos)) continue;
        out.push_back({static_cast<int>(i), 1.0f / std::max(d * d, 0.01f)});
        if (static_cast<int>(out.size()) >= k) break;
    }
    if (out.empty()) {
        const auto one = Nearest(at, 1, 1e9f);
        if (!one.empty()) out.push_back({static_cast<int>(one[0]), 1.0f});
    }
    float sum = 0.0f;
    for (const Near& n : out) sum += n.weight;
    for (Near& n : out) n.weight /= sum;
    return out;
}

Probe Field::At(const glm::vec3& at, const RayFn& ray) const {
    Probe out;
    out.pos = at;
    if (probes_.empty()) {
        out.open = 1.0f;
        return out;
    }
    out.t60 = out.early = out.late = Bands::All(0.0f);
    float echo = 0.0f;
    for (const Near& n : Around(at, ray)) {
        const Probe& p = probes_[static_cast<size_t>(n.probe)];
        const float  w = n.weight;
        out.t60 += p.t60 * w, out.early += p.early * w, out.late += p.late * w;
        out.earlyDir += p.earlyDir * w, out.lateDir += p.lateDir * w;
        out.open += p.open * w, out.firstDelay += p.firstDelay * w, out.meanFree += p.meanFree * w;
        out.echoLevel += p.echoLevel * w, echo += p.echoDelay * p.echoLevel * w;
    }
    out.echoDelay = out.echoLevel > 0.0f ? echo / out.echoLevel : 0.0f;
    return out;
}

Field::Route Field::Way(const glm::vec3& from, const glm::vec3& to, const RayFn& ray, float maxLength) const {
    Route r;
    if (Clear(ray, from, to)) {
        r.found = true, r.length = glm::distance(from, to), r.points = {from, to};
        return r;
    }
    if (probes_.empty()) return r;
    // The probes each end sees.
    auto seen = [&](const glm::vec3& at) {
        std::vector<std::pair<uint32_t, float>> out;
        for (uint32_t i : Nearest(at, 16, 4.0f * cell_))
            if (Clear(ray, at, probes_[i].pos)) out.push_back({i, glm::distance(at, probes_[i].pos)});
        return out;
    };
    const auto starts = seen(from), ends = seen(to);
    if (starts.empty() || ends.empty()) return r;

    // Dijkstra over the links, from the probes `from` sees to those `to` sees.
    thread_local std::vector<float> cost;
    thread_local std::vector<int>   prev;
    cost.assign(probes_.size(), std::numeric_limits<float>::max());
    prev.assign(probes_.size(), -1);
    using Item = std::pair<float, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (const auto& s : starts) cost[s.first] = s.second, open.push({s.second, s.first});
    float best = maxLength;
    int   last = -1;
    while (!open.empty()) {
        const auto [c, i] = open.top();
        open.pop();
        if (c > cost[i]) continue;
        if (c >= best) break;
        for (const auto& e : ends)
            if (e.first == i && c + e.second < best) best = c + e.second, last = static_cast<int>(i);
        const Probe& p = probes_[i];
        for (uint32_t k = p.firstLink; k < p.firstLink + p.links; ++k) {
            const Link& l  = links_[k];
            const float nc = c + l.distance;
            if (nc < cost[l.to] && nc < best) cost[l.to] = nc, prev[l.to] = static_cast<int>(i), open.push({nc, l.to});
        }
    }
    if (last < 0) return r;
    std::vector<glm::vec3> chain{to};
    for (int i = last; i >= 0; i = prev[static_cast<size_t>(i)]) chain.push_back(probes_[static_cast<size_t>(i)].pos);
    chain.push_back(from);
    std::reverse(chain.begin(), chain.end());

    // Pulled tight: from each point, on to the furthest one it sees.
    std::vector<glm::vec3> pts{from};
    for (size_t i = 0; i + 1 < chain.size();) {
        size_t j = chain.size() - 1;
        while (j > i + 1 && !Clear(ray, chain[i], chain[j])) --j;
        pts.push_back(chain[j]);
        i = j;
    }
    // Each corner moved toward the straight line past it, as far as both its sides still see
    // (to the edge it bends round, nearer than the probe it was).
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            const glm::vec3 a = pts[i - 1], b = pts[i + 1], c = pts[i];
            const glm::vec3 ab = b - a;
            const float     t  = std::clamp(glm::dot(c - a, ab) / std::max(glm::dot(ab, ab), 1e-6f), 0.0f, 1.0f);
            const glm::vec3 q  = a + ab * t;
            float           lo = 0.0f, hi = 1.0f;
            for (int k = 0; k < 8; ++k) {
                const float     mid = 0.5f * (lo + hi);
                const glm::vec3 m   = c + (q - c) * mid;
                (Clear(ray, a, m) && Clear(ray, m, b) ? lo : hi) = mid;
            }
            pts[i] = c + (q - c) * lo;
        }
    float length = 0.0f;
    for (size_t i = 1; i < pts.size(); ++i) length += glm::distance(pts[i - 1], pts[i]);
    r.found = length <= maxLength, r.length = length, r.points = std::move(pts);
    return r;
}

std::vector<Field::Arrival> Field::Spread(const glm::vec3& source, const RayFn& ray, float maxLength) const {
    const size_t         n = probes_.size();
    std::vector<Arrival> out(n);
    if (n == 0) return out;
    // Lazy Theta*: each probe's way (its length) and the corner it is reached from (-1 the source
    // itself). A probe is taken to see its neighbour's corner as it is put in the queue, and that
    // is checked with one ray when it comes out; not seen, the best of its neighbours done instead.
    std::vector<float> cost(n, std::numeric_limits<float>::max());
    std::vector<int>   from(n, -2);
    std::vector<char>  done(n, 0);
    auto               at = [&](int i) { return i < 0 ? source : probes_[static_cast<size_t>(i)].pos; };
    auto               of = [&](int i) { return i < 0 ? 0.0f : cost[static_cast<size_t>(i)]; };
    using Item           = std::pair<float, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (uint32_t i : Nearest(source, 16, 4.0f * cell_))
        if (Clear(ray, source, probes_[i].pos)) cost[i] = glm::distance(source, probes_[i].pos), from[i] = -1, open.push({cost[i], i});
    std::vector<char> checked(n, 0);
    for (size_t i = 0; i < n; ++i) checked[i] = from[i] == -1;
    while (!open.empty()) {
        const auto [c, i] = open.top();
        open.pop();
        if (done[i] || c > cost[i]) continue;
        const Probe& p = probes_[i];
        if (!checked[i] && !Clear(ray, at(from[i]), p.pos)) {
            // Its corner does not see it: the best neighbour done.
            cost[i] = std::numeric_limits<float>::max();
            for (uint32_t k = p.firstLink; k < p.firstLink + p.links; ++k) {
                const uint32_t j = links_[k].to;
                if (done[j] && cost[j] + links_[k].distance < cost[i]) cost[i] = cost[j] + links_[k].distance, from[i] = static_cast<int>(j);
            }
        }
        checked[i] = 1, done[i] = 1;
        if (cost[i] > maxLength) continue;
        const int       corner = from[i];
        const glm::vec3 seat   = at(corner);
        for (uint32_t k = p.firstLink; k < p.firstLink + p.links; ++k) {
            const uint32_t j = links_[k].to;
            if (done[j]) continue;
            const float nc = of(corner) + glm::distance(seat, probes_[j].pos);
            if (nc < cost[j] && nc <= maxLength) cost[j] = nc, from[j] = corner, open.push({nc, j});
        }
    }
    // What arrives: the way round (straight where seen), and through what is between.
    ParallelFor(static_cast<int>(n), settings_.threads, [&](int k) {
        const size_t i = static_cast<size_t>(k);
        Arrival&     a = out[i];
        const float  d = std::max(glm::distance(source, probes_[i].pos), 1.0f);
        a.seen         = from[i] == -1 && done[i];
        a.reached      = done[i] && cost[i] <= maxLength;
        if (a.reached) {
            a.length       = std::max(cost[i], 1.0f);
            a.extra        = std::max(a.length - d, 0.0f);
            const Bands g  = AirGains(a.length) * (a.seen ? Bands::All(1.0f) : DiffractionGains(a.extra));
            a.round        = g * g * (1.0f / (a.length * a.length));
        }
        if (!a.seen && d <= maxLength) {
            const Bands t = Through(source, probes_[i].pos, ray) * AirGains(d);
            a.through     = t * t * (1.0f / (d * d));
        }
        a.energy = a.round + a.through;
    });
    return out;
}

ReverbDesc ReverbFor(const Probe& here, const glm::vec3& forward, const glm::vec3& up) {
    ReverbDesc r;
    const float early = here.early[kMid], late = here.late[kMid], total = early + late;
    // The level: the reverberant energy against the direct a metre off is 16 pi / R in a diffuse
    // room (R the room constant); the game's measured rooms sent 0.4 of its root.
    r.gain = std::clamp(0.4f * std::sqrt(std::max(total, 0.0f)), 0.0f, 1.0f);
    const float mid = std::max(here.t60[kMid], 0.05f);
    r.decayTime     = std::clamp(mid, 0.1f, 20.0f);
    r.decayHFRatio  = std::clamp(here.t60[kHigh] / mid, 0.1f, 2.0f);
    r.decayLFRatio  = std::clamp(here.t60[kLow] / mid, 0.1f, 2.0f);
    if (total > 1e-9f) {
        r.gainHF = std::clamp(std::sqrt((here.early[kHigh] + here.late[kHigh]) / total), 0.0f, 1.0f);
        r.gainLF = std::clamp(std::sqrt((here.early[kLow] + here.late[kLow]) / total), 0.0f, 1.0f);
    }
    // Early against late: at half and half both are at OpenAL's usual 1.26.
    const float e     = total > 1e-9f ? early / total : 0.5f;
    r.reflectionsGain = std::min(1.78f * std::sqrt(e), 3.16f);
    r.lateGain        = std::min(1.78f * std::sqrt(1.0f - e), 10.0f);
    r.reflectionsDelay = std::clamp(here.firstDelay, 0.0f, 0.3f);
    r.lateDelay        = std::clamp(here.meanFree / kSpeed, 0.004f, 0.1f);
    r.density          = 0.3f + 0.7f * std::clamp(here.meanFree / 8.0f, 0.0f, 1.0f);  // a small room: its echoes few and apart
    r.diffusion        = 0.9f;
    // Where they come from, in the listener's frame (x right, y up, z ahead).
    const glm::vec3 f = glm::normalize(forward), u = glm::normalize(up - f * glm::dot(up, f)), right = glm::cross(f, u);
    auto            frame = [&](const glm::vec3& d) { return glm::vec3(glm::dot(d, right), glm::dot(d, u), glm::dot(d, f)); };
    r.reflectionsPan = frame(here.earlyDir);
    r.latePan        = frame(here.lateDir);
    if (here.echoDelay > 0.0f && total > 1e-9f) {
        r.echoTime  = std::clamp(here.echoDelay, 0.075f, 0.25f);
        r.echoDepth = std::clamp(std::sqrt(here.echoLevel / total), 0.0f, 1.0f);
    }
    return r;
}

Bands Through(const glm::vec3& from, const glm::vec3& to, const RayFn& ray, int* crossed, int most) {
    Bands     t;
    glm::vec3 pos = from;
    const glm::vec3 d = to - from;
    float     left = glm::length(d);
    int       count = 0, ignore = -1;
    std::vector<int> seen;
    if (left > 1e-4f) {
        const glm::vec3 dir = d / left;
        for (int step = 0; step < 4 * most + 4 && left > 0.0f; ++step) {
            Hit h;
            if (!ray(pos, dir, left, ignore, h)) break;
            // (Each thing once: the far side of a mesh met again is the same wall.)
            if (std::find(seen.begin(), seen.end(), h.body) == seen.end() || h.body < 0) {
                if (count < most) t *= MaterialAt(h.material).transmission;
                ++count;
                seen.push_back(h.body);
            }
            const float on = h.distance + kLift;
            pos += dir * on, left -= on, ignore = h.body;
        }
    }
    if (crossed) *crossed = count;
    return t;
}

}  // namespace se::acoustics
