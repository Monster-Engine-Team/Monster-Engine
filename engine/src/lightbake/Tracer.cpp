#include "engine/lightbake/Tracer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>

#include "spv/look.h"
#include "spv/near.h"
#include "spv/shares.h"
#include "spv/sight.h"
#include "spv/trace.h"
#include "Gpu.h"
#include "engine/lightbake/Parallel.h"
#include "engine/lightbake/Steps.h"
#include "shaders/shared.h"

namespace se::bake {
namespace {

constexpr double kPi = std::numbers::pi;

// One dispatch: long enough to be worth sending, short enough for the desktop not to notice.
constexpr double   kStepSeconds = 0.02;
constexpr uint32_t kGroup       = 64;         // local_size_x
constexpr uint32_t kMostSlots   = 1u << 19;   // runs kept on the card at once: 64 MB of sums
constexpr size_t   kMostPlaces  = 2'000'000;  // 72 MB

float Highest(const vec3& v) {
    return std::max({v.x, v.y, v.z});
}

bool Finite(const vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool Usable(const vec3& normal) {
    const float square = glm::dot(normal, normal);
    return square > 0.0f && std::isfinite(square);
}

struct Lists {
    std::vector<vec3>          positions, normals;
    std::vector<vec2>          uvs;
    std::vector<gpu::Triangle> triangles;
    std::vector<gpu::Surface>  surfaces;
    std::vector<vec4>          texels;
    std::vector<gpu::Glower>   glowers;
    std::vector<uint32_t>      order;  // of each triangle, its number in the scene, mesh after mesh
};

Lists Flatten(const Scene& scene, gpu::World& world) {
    Lists list;
    for (const Texture& t : scene.textures) list.texels.insert(list.texels.end(), t.texels.begin(), t.texels.end());
    for (const Material& m : scene.materials) {
        gpu::Surface& s = list.surfaces.emplace_back();
        s.albedo        = m.albedo;
        s.glow          = m.glow;
        s.through       = m.through;
        s.mirror        = m.mirror;
        s.sheet         = m.sheet;
        if (m.texture < 0) continue;
        for (int i = 0; i < m.texture; ++i) s.texel += static_cast<uint32_t>(scene.textures[i].texels.size());
        s.width  = static_cast<uint32_t>(scene.textures[m.texture].width);
        s.height = static_cast<uint32_t>(scene.textures[m.texture].height);
    }
    for (const Mesh& m : scene.meshes) {
        list.positions.insert(list.positions.end(), m.position.begin(), m.position.end());
        list.normals.insert(list.normals.end(), m.normal.begin(), m.normal.end());
        list.uvs.insert(list.uvs.end(), m.uv.begin(), m.uv.end());
    }
    const bool pastGlow = std::ranges::any_of(scene.lamps, &Lamp::pastGlow);
    const auto Holed    = [&](const Mesh& m) {  // rays ask it whether they are stopped
        const Material& of = scene.materials[m.material];
        return (of.cutout && of.texture >= 0) || of.through > 0.0f || (pastGlow && of.glow != vec3(0.0f));
    };
    for (const bool holed : {false, true}) {
        if (holed) world.firstHoled = static_cast<uint32_t>(list.triangles.size());
        uint32_t first = 0, before = 0;
        for (uint32_t number = 0; const Mesh& m : scene.meshes) {
            if (Holed(m) == holed)
                for (size_t i = 0; i + 2 < m.index.size(); i += 3)
                    list.order.push_back(before + static_cast<uint32_t>(i / 3)), list.triangles.push_back({first + glm::uvec3(m.index[i], m.index[i + 1], m.index[i + 2]), static_cast<uint32_t>(m.material), number});
            first += static_cast<uint32_t>(m.position.size()), before += static_cast<uint32_t>(m.index.size() / 3), ++number;
        }
    }

    double power = 0.0;
    for (uint32_t i = 0; i < list.triangles.size(); ++i) {
        gpu::Triangle& t = list.triangles[i];
        for (int k = 0; k < 3; ++k)
            if (!Finite(list.positions[t.corner[k]])) throw std::invalid_argument("the scene has a corner whose position is not a number");
        // A corner whose normal is not a number spoils what is between it and the others: the triangle
        // gets corners of its own, with its face's normal.
        const auto Spoilt = [&](uint32_t corner) { return !std::isfinite(glm::dot(list.normals[corner], list.normals[corner])); };
        if (Spoilt(t.corner.x) || Spoilt(t.corner.y) || Spoilt(t.corner.z)) {
            const glm::dvec3 low = list.positions[t.corner.x];
            const vec3       across =
                glm::normalize(glm::cross(glm::dvec3(list.positions[t.corner.y]) - low, glm::dvec3(list.positions[t.corner.z]) - low));
            for (int k = 0; k < 3; ++k) {
                list.positions.push_back(vec3(list.positions[t.corner[k]]));
                list.uvs.push_back(vec2(list.uvs[t.corner[k]]));
                list.normals.push_back(Finite(across) ? across : vec3(0, 1, 0));  // without an area no ray meets it
                t.corner[k] = static_cast<uint32_t>(list.positions.size() - 1);
            }
        }
        const glm::dvec3 a = list.positions[t.corner.x], ab = glm::dvec3(list.positions[t.corner.y]) - a,
                         ac = glm::dvec3(list.positions[t.corner.z]) - a;
        const double mine   = 0.5 * glm::length(glm::cross(ab, ac)) * Luminance(list.surfaces[t.material].glow);
        if (!(mine > 0.0)) continue;
        list.glowers.push_back({i, static_cast<float>(power)});
        power += mine;
    }
    for (gpu::Glower& g : list.glowers) g.below = static_cast<float>(g.below / power);
    world.glowerCount = static_cast<uint32_t>(list.glowers.size());
    world.glowerPower = static_cast<float>(power);
    return list;
}

// Where the sky is bright. A cell is a texel's square, and its weight the mean brightness over it of
// the picture read between texels, so no lit direction has a chance of 0.
struct SkyTables {
    std::vector<float> rows, columns, density;
};
SkyTables SkyChances(const Texture& sky) {
    SkyTables  t;
    const int  w = sky.width, h = sky.height;
    const auto At = [&](int x, int y) { return Luminance(vec3(sky.texels[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + (x + w) % w])); };
    std::vector<double> cell(static_cast<size_t>(w) * h), row(h);
    constexpr double    kBlend[3] = {0.125, 0.75, 0.125};
    for (int y = 0; y < h; ++y) {
        const double band = std::sin((double(y + 1) / h - 0.5) * kPi) - std::sin((double(y) / h - 0.5) * kPi);
        for (int x = 0; x < w; ++x) {
            double mean = 0.0;
            for (int j = 0; j < 3; ++j)
                for (int i = 0; i < 3; ++i) mean += kBlend[i] * kBlend[j] * At(x + i - 1, y + j - 1);
            row[y] += cell[static_cast<size_t>(y) * w + x] = mean * band;
        }
    }
    const double total = std::accumulate(row.begin(), row.end(), 0.0);
    if (!(total > 0.0)) return t;
    double below = 0.0;
    for (int y = 0; y < h; ++y) {
        t.rows.push_back(static_cast<float>(below / total));
        below += row[y];
        double left = 0.0;
        for (int x = 0; x < w; ++x) {
            const double mine = cell[static_cast<size_t>(y) * w + x];
            t.columns.push_back(row[y] > 0.0 ? static_cast<float>(left / row[y]) : static_cast<float>(x) / static_cast<float>(w));
            t.density.push_back(static_cast<float>(mine / total * w * h));
            left += mine;
        }
        t.columns.push_back(1.0f);
    }
    t.rows.push_back(1.0f);
    return t;
}

}  // namespace

struct Tracer::Data {
    gpu::Gpu          gpu;
    gpu::Gpu::Buffer  world, known, knownMeshes, knownCorners, knownTexels, knownBrights, knownGlowing, knownReceivers;
    size_t            meshes = 0;
    std::vector<uint32_t> order;  // Lists'
    gpu::Gpu::Program trace, shares, look, near, sight;
    size_t            lamps     = 0;
    double            traceRate = 1e5, shareRate = 1e6;  // paths a second, learnt on the way
    Spent             spent;

    explicit Data(bool checked) : gpu(checked) {}
};

Tracer::Tracer(const Scene& scene, bool checked) : data_(std::make_unique<Data>(checked)) {
    Data&       d = *data_;
    gpu::World  world{};
    Lists list = Flatten(scene, world);
    d.meshes         = scene.meshes.size();
    d.order          = std::move(list.order);

    const auto positions = d.gpu.Make(list.positions);
    world.positions      = positions.address;
    world.normals        = d.gpu.Make(list.normals).address;
    world.uvs            = d.gpu.Make(list.uvs).address;
    world.triangles      = d.gpu.Make(list.triangles).address;
    world.surfaces       = d.gpu.Make(list.surfaces).address;
    world.texels         = d.gpu.Make(list.texels).address;
    world.glowers        = d.gpu.Make(list.glowers).address;

    std::vector<glm::uvec3> corners;
    corners.reserve(list.triangles.size());
    for (const gpu::Triangle& t : list.triangles) corners.push_back(t.corner);
    auto indices = d.gpu.Make(corners);
    world.tree   = d.gpu.Tree({.positions = positions.address,
                               .indices   = indices.address,
                               .vertices  = static_cast<uint32_t>(list.positions.size()),
                               .solid     = world.firstHoled,
                               .holed     = static_cast<uint32_t>(list.triangles.size()) - world.firstHoled});
    d.gpu.Free(indices);

    std::vector<gpu::Bulb> bulbs;
    for (const Lamp& lamp : scene.lamps)
        bulbs.push_back({lamp.at, lamp.radius, lamp.radiance, Usable(lamp.to) ? glm::normalize(lamp.to) : vec3(0.0f, -1.0f, 0.0f), lamp.outer, std::max(lamp.inner, lamp.outer + 1e-4f), lamp.range, lamp.least, lamp.pastGlow});
    d.lamps         = bulbs.size();
    world.bulbs     = d.gpu.Make(bulbs).address;
    world.bulbCount = static_cast<uint32_t>(bulbs.size());

    if (scene.HasSun()) {
        const double sine = std::sin(double(scene.sun.radius));
        world.sunTo       = glm::normalize(scene.sun.to);
        world.sunHeight   = static_cast<float>(sine * sine / (1.0 + std::sqrt(1.0 - sine * sine)));
        world.sunRadiance = vec3(glm::dvec3(scene.sun.irradiance) / (kPi * sine * sine));
    }

    if (scene.sky.width) {
        const SkyTables tables = SkyChances(scene.sky);
        if (!tables.rows.empty()) {
            world.skyWidth   = static_cast<uint32_t>(scene.sky.width);
            world.skyHeight  = static_cast<uint32_t>(scene.sky.height);
            world.sky        = d.gpu.Make(scene.sky.texels).address;
            world.skyRows    = d.gpu.Make(tables.rows).address;
            world.skyColumns = d.gpu.Make(tables.columns).address;
            world.skyDensity = d.gpu.Make(tables.density).address;
        }
    }
    d.world  = d.gpu.Make(std::vector{world});
    d.trace  = d.gpu.Load(trace_spv, sizeof(gpu::TraceStep));
    d.shares = d.gpu.Load(shares_spv, sizeof(gpu::ShareStep));
    d.look   = d.gpu.Load(look_spv, sizeof(gpu::LookStep));
    d.near   = d.gpu.Load(near_spv, sizeof(gpu::NearStep));
    d.sight  = d.gpu.Load(sight_spv, sizeof(gpu::SightStep));
}

Tracer::~Tracer() = default;

int Tracer::Complaints() const {
    return data_->gpu.Complaints();
}

namespace {

// Ranges [first, last) of the caller's list that go to the card together, with their places side by side.
struct Piece {
    size_t                     first = 0, last = 0;
    std::span<const gpu::Spot> spots;
    std::vector<gpu::Span>     spans;
};

static_assert(sizeof(Place) == sizeof(gpu::Spot) && offsetof(Place, normal) == offsetof(gpu::Spot, normal) && offsetof(Place, face) == offsetof(gpu::Spot, face));

// The places of a piece as the card takes them, in `copy` where they are not so already. There are 64 to a
// texel, gigabytes in all: they are copied only where they have to be, and by every core.
std::span<const gpu::Spot> SpotsOf(std::span<const Place> places, std::span<const Range> ranges, const std::vector<gpu::Span>& spans, std::vector<gpu::Spot>& copy) {
    constexpr size_t  kTogether = 1024;  // ranges
    const size_t      count     = spans.empty() ? 0 : spans.back().first + size_t{spans.back().count};
    std::atomic<bool> broken = false, asTheyAre = true;
    Parallel(ranges.size(), [&](size_t i) {
        if (ranges[i].first != ranges[0].first + spans[i].first && asTheyAre.load(std::memory_order_relaxed))
            asTheyAre.store(false, std::memory_order_relaxed);
        for (const Place& p : places.subspan(ranges[i].first, ranges[i].count)) {
            if (!Finite(p.at) || !Usable(p.face)) broken = true;
            if (!Usable(p.normal)) asTheyAre = false;
        }
    }, kTogether);
    if (broken) throw std::invalid_argument("a place whose position or face is not a number");
    if (asTheyAre && count) return {reinterpret_cast<const gpu::Spot*>(&places[ranges[0].first]), count};
    if (copy.size() < count) copy.resize(count);
    Parallel(ranges.size(), [&](size_t i) {
        for (uint32_t k = 0; k < ranges[i].count; ++k) {
            const Place& p          = places[ranges[i].first + k];
            copy[spans[i].first + k] = {p.at, Usable(p.normal) ? p.normal : p.face, p.face};
        }
    }, kTogether);
    return std::span(copy).first(count);
}

template <class F>
void InPieces(std::span<const Place> places, std::span<const Range> ranges, uint32_t batches, F work) {
    const size_t           most = std::max<size_t>(kMostSlots / batches, 1);
    std::vector<gpu::Spot> copy;
    for (Piece piece; piece.last < ranges.size(); piece.first = piece.last) {
        uint32_t spots = 0;
        piece.spans.clear();
        for (; piece.last < ranges.size() && piece.spans.size() < most && spots < kMostPlaces; ++piece.last) {
            piece.spans.push_back({spots, ranges[piece.last].count});
            spots += ranges[piece.last].count;
        }
        piece.spots = SpotsOf(places, ranges.subspan(piece.first, piece.last - piece.first), piece.spans, copy);
        work(piece);
    }
}

uint32_t Groups(uint32_t slots) {
    return (slots + kGroup - 1) / kGroup;
}

}  // namespace

namespace {

// The mean of some runs of one range, each run weighing the same, and how far apart they are.
struct Half {
    glm::dvec3 light{0.0}, variance{0.0}, radiance[9] = {};  // `variance` is that of the mean
    double     inside = 0.0;
};

Half MeanOf(std::span<const gpu::Sum> runs) {
    Half         h;
    glm::dvec3   square(0.0);
    const double share = 1.0 / static_cast<double>(runs.size());
    for (const gpu::Sum& s : runs) {
        const double     one  = 1.0 / s.paths;
        const glm::dvec3 mean = glm::dvec3(s.light) * one;
        h.light += mean * share;
        square += mean * mean * share;
        for (int k = 0; k < 9; ++k) h.radiance[k] += glm::dvec3(s.radiance[k]) * (one * share);
        h.inside += s.inside * one * share;
    }
    if (runs.size() > 1) h.variance = glm::max(square - h.light * h.light, 0.0) / static_cast<double>(runs.size() - 1);
    return h;
}

// What Student's t does not go over in 95 % of cases, either side: Cornish and Fisher.
double Student95(double freedom) {
    constexpr double z = 1.959964;
    return z + (z * z * z + z) / (4.0 * freedom) + (5.0 * std::pow(z, 5) + 16.0 * z * z * z + 3.0 * z) / (96.0 * freedom * freedom);
}

constexpr uint32_t kRounds = 10;  // times a range is asked whether it knows enough

// The bright texels, and `texels` told which of them they are. `corners`: three places for each triangle.
std::vector<gpu::Bright> BrightTexels(const KnownLight& light, std::span<const vec3> positions, std::span<const glm::uvec3> triangles, std::vector<vec4>& texels) {
    std::vector<gpu::Bright> found;
    if (light.bright <= 0.0f || light.texels.empty()) return found;
    const vec2 size(light.width, light.height);
    const auto Each = [&](auto&& work) {
        for (size_t i = 0; i < triangles.size(); ++i) {
            const vec3* corner = &light.corners[3 * i];
            if (corner[0].z > -1.5f && corner[0].z < 0.0f) {
                const vec2  a = vec2(corner[0]) * size, ab = vec2(corner[1]) * size - a, ac = vec2(corner[2]) * size - a;
                const float turn = ab.x * ac.y - ab.y * ac.x;
                if (std::abs(turn) < 1e-6f) continue;
                const vec3 at = positions[triangles[i].x], pb = positions[triangles[i].y] - at, pc = positions[triangles[i].z] - at;
                // What a texel to the right, and one up, is in the world.
                const vec3       across = (pb * ac.y - pc * ab.y) / turn, up = (pc * ab.x - pb * ac.x) / turn;
                const auto       Share  = [&](const vec2& p) { const vec2 d = p - a; return vec2(d.x * ac.y - d.y * ac.x, ab.x * d.y - ab.y * d.x) / turn; };
                const glm::ivec2 low    = glm::max(glm::ivec2(glm::floor(glm::min(a, a + glm::min(ab, ac)))), 0), high = glm::min(glm::ivec2(glm::floor(glm::max(a, a + glm::max(ab, ac)))), glm::ivec2(size) - 1);
                for (int y = low.y; y <= high.y; ++y)
                    for (int x = low.x; x <= high.x; ++x) {
                        vec4& texel = texels[static_cast<size_t>(y) * light.width + x];
                        if (texel.a > 0.0f) work(texel, static_cast<uint32_t>(y * light.width + x), vec2(x, y), at - across * a.x - up * a.y, across, up, Share);
                    }
            }
        }
    };
    const auto Inside = [](const vec2& w) { return w.x >= 0.0f && w.y >= 0.0f && w.x + w.y <= 1.0f; };
    double     power = 0.0, area = 0.0;
    Each([&](const vec4& texel, uint32_t, const vec2& p, const vec3&, const vec3& across, const vec3& up, const auto& Share) {
        if (!Inside(Share(p + 0.5f))) return;
        const double mine = glm::length(glm::cross(across, up));
        area += mine, power += mine * Luminance(vec3(texel));
    });
    const double least = light.bright * power / std::max(area, 1e-20);
    double       below = 0.0;
    Each([&](vec4& texel, uint32_t number, const vec2& p, const vec3& origin, const vec3& across, const vec3& up, const auto& Share) {
        const double one = Luminance(vec3(texel));
        if (texel.a > 1.5f || one <= least || !(one > 0.0)) return;
        for (int k = 0; k < 16; ++k) {
            if (!Inside(Share(p + (vec2(k % 4, k / 4) + 0.5f) / 4.0f))) continue;
            found.push_back({origin + across * p.x + up * p.y, across, up, number, static_cast<float>(below), static_cast<float>(one)});
            below += one * glm::length(glm::cross(across, up));
            texel.a = static_cast<float>(found.size() + 1);
            return;
        }
    });
    for (gpu::Bright& b : found) b.below = static_cast<float>(b.below / below), b.odds = static_cast<float>(b.odds / below);
    return found;
}

}  // namespace

void Tracer::Recall(const Scene& drawn, const KnownLight& light) {
    Data&                   d = *data_;
    std::vector<vec3>       positions;
    std::vector<glm::uvec3> triangles;
    std::vector<uint32_t>   meshes;
    std::vector<uint32_t>   receivers(d.meshes);
    triangles.reserve(light.corners.size() / 3);
    meshes.reserve(light.corners.size() / 3);
    for (const Mesh& m : drawn.meshes) {
        if (light.mappedOnly && !m.mapped) continue;
        if (m.source < 0 || static_cast<size_t>(m.source) >= d.meshes) throw std::invalid_argument("a piece of no mesh of the scene");
        receivers[static_cast<size_t>(m.source)] = 1;
        const uint32_t first = static_cast<uint32_t>(positions.size());
        positions.insert(positions.end(), m.position.begin(), m.position.end());
        for (size_t i = 0; i + 2 < m.index.size(); i += 3) triangles.push_back(first + glm::uvec3(m.index[i], m.index[i + 1], m.index[i + 2])), meshes.push_back(static_cast<uint32_t>(m.source));
    }
    if (triangles.empty() || light.corners.size() != 3 * triangles.size() || (!light.glowing.empty() && light.glowing.size() != d.order.size())) throw std::invalid_argument("known light for another scene");
    for (auto* b : {&d.known, &d.knownMeshes, &d.knownCorners, &d.knownTexels, &d.knownBrights, &d.knownGlowing, &d.knownReceivers}) d.gpu.Free(*b);
    std::vector<vec4>              texels  = light.texels.empty() ? std::vector<vec4>(1, vec4(0.0f)) : light.texels;
    const std::vector<gpu::Bright> brights = BrightTexels(light, positions, triangles, texels);
    auto           at = d.gpu.Make(positions), corners = d.gpu.Make(triangles);
    const uint64_t tree = d.gpu.Tree({.positions = at.address, .indices = corners.address, .vertices = static_cast<uint32_t>(positions.size()), .holed = static_cast<uint32_t>(triangles.size())});
    d.gpu.Free(at), d.gpu.Free(corners);
    // The full scene still blocks rays. Only the second query, for lightmap coordinates,
    // can be skipped on a mesh that has no receiver in the compact tree.
    if (std::ranges::find(receivers, 0u) != receivers.end()) d.knownReceivers = d.gpu.Make(receivers);
    d.knownMeshes  = d.gpu.Make(meshes);
    d.knownCorners = d.gpu.Make(light.corners);
    d.knownTexels  = d.gpu.Make(texels);
    std::vector<vec4> glowing;
    if (!light.glowing.empty())
        for (const uint32_t of : d.order) glowing.push_back(light.glowing[of]);
    d.knownGlowing = glowing.empty() ? gpu::Gpu::Buffer{} : d.gpu.Make(glowing);
    d.knownBrights = d.gpu.Make(brights.empty() ? std::vector<gpu::Bright>(1) : brights);
    d.known        = d.gpu.Make(std::vector{gpu::Known{tree, d.knownMeshes.address, d.knownCorners.address, d.knownTexels.address, d.knownBrights.address, d.knownGlowing.address, static_cast<uint32_t>(brights.size()), static_cast<uint32_t>(std::max(light.width, 1)), static_cast<uint32_t>(std::max(light.height, 1)), light.nearest, d.knownReceivers.address}});
}

std::vector<Traced> Tracer::Trace(std::span<const Place> places, std::span<const Range> ranges, const TraceAsk& ask) {
    Data&               d = *data_;
    std::vector<Traced> answer(ranges.size());
    const bool          stops   = ask.enough > 0.0f;
    if (ask.recall && !d.known.address) throw std::invalid_argument("no known light to recall");
    const bool          parted  = ask.parts > 1;
    if (parted && (stops || ask.batches > 1 || ask.paths % ask.parts)) throw std::invalid_argument("only a whole run of its own can be traced in parts");
    const uint32_t      batches = parted ? ask.parts : std::max((ask.batches + stops) / (1u + stops) * (1u + stops), stops ? 4u : 1u);
    const uint32_t      paths = std::max((ask.paths + batches - 1) / batches, 1u), rounds = stops ? std::min(kRounds, paths) : 1;
    const uint64_t work = uint64_t(ranges.size()) * batches * paths;
    uint64_t completed = 0;
    if (!stops && work) Aside::Work(0, work);
    InPieces(places, ranges, batches, [&](const Piece& piece) {
        const uint32_t        count = static_cast<uint32_t>(piece.spans.size());
        std::vector<uint32_t> working(count);
        std::iota(working.begin(), working.end(), 0u);
        std::vector<gpu::Sum> sums(static_cast<size_t>(count) * batches);
        auto                  spots = d.gpu.Make(piece.spots), spans = d.gpu.Make(piece.spans), list = d.gpu.Make(working),
             total = d.gpu.Make(sums.size() * sizeof(gpu::Sum));
        d.gpu.Clear(total, sums.size() * sizeof(gpu::Sum));

        gpu::TraceStep step{.scene      = d.world.address,
                            .spots      = spots.address,
                            .spans      = spans.address,
                            .working    = list.address,
                            .sums       = total.address,
                            .known      = d.known.address,
                            .batches    = batches,
                            .seed       = ask.seed,
                            .firstRange = static_cast<uint32_t>(piece.first),
                            .take       = (ask.straight ? gpu::kTakeLamps : 0u) | (ask.sky ? gpu::kTakeSky : 0u) | (ask.surfaces ? gpu::kTakeSurfaces : 0u),
                            .plain      = ask.plain,
                            .bounces    = ask.bounces ? ask.bounces : ~0u,
                            .recall     = ask.recall,
                            .apart      = parted ? paths : 0u};

        // A range stops when its runs agree. Stopping on the numbers that are then kept would favour
        // the runs that missed something bright, so the runs are in two halves and each half is kept
        // as it was when the other one knew enough: its paths had no say in when to stop.
        std::vector<Half>    kept(stops ? 2 * static_cast<size_t>(count) : 0);
        std::vector<uint8_t> done(count, 0);
        const uint32_t       half = batches / 2;
        const double         sure = stops ? Student95(half - 1.0) * std::sqrt(0.5) : 0.0;
        const auto           Runs = [&](uint32_t range, uint32_t first, uint32_t many) {
            return std::span<const gpu::Sum>(sums).subspan(size_t(range) * batches + first, many);
        };

        uint64_t allPaths = 0, allRays = 0;
        for (uint32_t round = 0; round < rounds && !working.empty(); ++round) {
            const uint32_t from = static_cast<uint32_t>(uint64_t(paths) * round / rounds),
                           to   = static_cast<uint32_t>(uint64_t(paths) * (round + 1) / rounds);
            gpu::InSteps(static_cast<uint32_t>(working.size()) * batches, from, to - from, kStepSeconds, d.traceRate,
                         [&](uint32_t firstSlot, uint32_t slots, uint32_t firstPath, uint32_t many) {
                             step.firstSlot       = firstSlot;
                             step.slots           = slots;
                             step.firstPath       = firstPath;
                             step.paths           = many;
                             const double seconds = d.gpu.Run(d.trace, &step, sizeof step, Groups(slots));
                             completed += uint64_t(slots) * many;
                             if (!stops) Aside::Work(completed, work);
                             d.spent.seconds += seconds;
                             return seconds;
                         });
            d.gpu.Read(total, sums.data(), sums.size() * sizeof(gpu::Sum));
            uint64_t broken = 0;
            for (const uint32_t range : working)
                for (const gpu::Sum& run : Runs(range, 0, batches)) {
                    if (run.paths != to) throw std::runtime_error("the card did not trace every path once");
                    broken += run.broken;
                    if (!stops) {
                        allPaths += run.paths;
                        allRays += run.rays;
                    }
                }
            if (broken) throw std::runtime_error(std::to_string(broken) + " paths brought something that is not a number");
            if (!stops) break;
            for (const uint32_t range : working) {
                const Half h[2] = {MeanOf(Runs(range, 0, half)), MeanOf(Runs(range, half, half))};
                for (int k = 0; k < 2; ++k) {
                    if (done[range] >> k & 1) continue;
                    const Half&      judge = h[1 - k];
                    const glm::dvec3 off = sure * glm::sqrt(judge.variance), allowed = double(ask.enough) * glm::max(judge.light, double(ask.dark));
                    if (round + 1 < rounds && glm::any(glm::greaterThan(off, allowed))) continue;
                    kept[2 * static_cast<size_t>(range) + k] = h[k];
                    done[range] |= 1 << k;
                }
            }
            if (std::erase_if(working, [&](uint32_t range) { return done[range] == 3; }) && !working.empty())
                d.gpu.Write(list, working.data(), working.size() * 4);
        }
        for (auto* b : {&spots, &spans, &list, &total}) d.gpu.Free(*b);

        if (stops) {
            for (const auto& sum : sums) {
                allPaths += sum.paths;
                allRays += sum.rays;
            }
        }
        Parallel(count, [&](size_t at) {
            const uint32_t i = static_cast<uint32_t>(at);
            Traced&        t = answer[piece.first + i];
            Half           h;
            if (stops) {
                const Half *a = &kept[2 * static_cast<size_t>(i)], *b = a + 1;
                h.light    = 0.5 * (a->light + b->light);
                h.variance = 0.25 * (a->variance + b->variance);
                h.inside   = 0.5 * (a->inside + b->inside);
                for (int k = 0; k < 9; ++k) h.radiance[k] = 0.5 * (a->radiance[k] + b->radiance[k]);
            } else {
                h = MeanOf(Runs(i, 0, batches));
                if (parted) h.variance = glm::dvec3(0.0);  // parts of one run tell nothing of how far it is off
            }
            t.arriving.light = vec3(h.light);
            for (int k = 0; k < 9; ++k) t.arriving.radiance[k] = vec3(h.radiance[k]);
            t.arriving.inside = static_cast<float>(h.inside);
            t.error           = vec3(glm::sqrt(h.variance));
            for (const gpu::Sum& s : Runs(i, 0, batches)) t.paths += s.paths;
        }, 1024);
        d.spent.paths += allPaths, d.spent.rays += allRays;
    });
    return answer;
}

Tracer::Spent Tracer::Spending() const {
    return data_->spent;
}

std::vector<Share> Tracer::Shares(std::span<const Place> places, std::span<const Range> ranges, int light, uint32_t rays, uint32_t seed) {
    Data&              d = *data_;
    std::vector<Share> answer(ranges.size());
    if (light >= static_cast<int>(d.lamps)) return answer;
    constexpr uint32_t batches = 16;
    const uint32_t     paths   = std::max((rays + batches - 1) / batches, 1u);
    InPieces(places, ranges, batches, [&](const Piece& piece) {
        const uint32_t             count = static_cast<uint32_t>(piece.spans.size());
        std::vector<gpu::ShareSum> sums(static_cast<size_t>(count) * batches);
        auto spots = d.gpu.Make(piece.spots), spans = d.gpu.Make(piece.spans), total = d.gpu.Make(sums.size() * sizeof(gpu::ShareSum));
        d.gpu.Clear(total, sums.size() * sizeof(gpu::ShareSum));
        gpu::ShareStep step{.scene      = d.world.address,
                            .spots      = spots.address,
                            .spans      = spans.address,
                            .sums       = total.address,
                            .batches    = batches,
                            .seed       = seed,
                            .firstRange = static_cast<uint32_t>(piece.first),
                            .light      = light};
        gpu::InSteps(count * batches, 0, paths, kStepSeconds, d.shareRate,
                     [&](uint32_t firstSlot, uint32_t slots, uint32_t firstPath, uint32_t many) {
                         step.firstSlot = firstSlot;
                         step.slots     = slots;
                         step.firstPath = firstPath;
                         step.paths     = many;
                         return d.gpu.Run(d.shares, &step, sizeof step, Groups(slots));
                     });
        d.gpu.Read(total, sums.data(), sums.size() * sizeof(gpu::ShareSum));
        for (auto* b : {&spots, &spans, &total}) d.gpu.Free(*b);
        for (uint32_t i = 0; i < count; ++i) {
            double lit = 0.0, open = 0.0, off = 0.0;
            for (uint32_t b = 0; b < batches; ++b) {
                lit += sums[static_cast<size_t>(i) * batches + b].lit;
                open += sums[static_cast<size_t>(i) * batches + b].open;
            }
            if (!(open > 0.0)) continue;
            const double share = lit / open;
            for (uint32_t b = 0; b < batches; ++b) {
                const gpu::ShareSum& s = sums[static_cast<size_t>(i) * batches + b];
                off += (s.lit - share * s.open) * (s.lit - share * s.open);
            }
            answer[piece.first + i] = {static_cast<float>(share), static_cast<float>(std::sqrt(off * batches / (batches - 1.0)) / open)};
        }
    });
    return answer;
}

std::vector<Nearness> Tracer::Near(std::span<const Place> places, uint32_t rays, uint32_t seed) {
    Data&                 d = *data_;
    std::vector<Nearness> answer(places.size());
    std::vector<Range>    ranges(places.size());
    for (size_t i = 0; i < ranges.size(); ++i) ranges[i] = {static_cast<uint32_t>(i), 1};
    InPieces(places, ranges, 1, [&](const Piece& piece) {
        const uint32_t    count = static_cast<uint32_t>(piece.spots.size());
        std::vector<vec3> read(count);
        auto              spots = d.gpu.Make(piece.spots), nears = d.gpu.Make(count * sizeof(vec3));
        gpu::NearStep     step{.scene      = d.world.address,
                               .spots      = spots.address,
                               .nears      = nears.address,
                               .rays       = rays,
                               .seed       = seed,
                               .firstPlace = static_cast<uint32_t>(piece.first)};
        const uint32_t    most = std::max((1u << 22) / rays / kGroup, 1u) * kGroup;
        for (; step.firstSlot < count; step.firstSlot += most) {
            step.slots = std::min(count - step.firstSlot, most);
            d.spent.seconds += d.gpu.Run(d.near, &step, sizeof step, Groups(step.slots));
            d.spent.rays += uint64_t{step.slots} * rays;
        }
        d.gpu.Read(nears, read.data(), count * sizeof(vec3));
        d.gpu.Free(spots), d.gpu.Free(nears);
        for (uint32_t i = 0; i < count; ++i) answer[piece.first + i] = {read[i].x, read[i].y, read[i].z};
    });
    return answer;
}

std::vector<Place> Tracer::Look(const Camera& camera, std::vector<uint8_t>& seen) {
    Data&          d       = *data_;
    const uint32_t count   = static_cast<uint32_t>(camera.width * camera.height);
    const vec3     forward = glm::normalize(camera.at - camera.from), right = glm::normalize(glm::cross(forward, vec3(0, 1, 0)));
    const float    edge = std::tan(glm::radians(camera.fov) * 0.5f);
    auto           hits = d.gpu.Make(count * sizeof(gpu::Seen));
    gpu::LookStep  step{.scene   = d.world.address,
                        .seen    = hits.address,
                        .from    = camera.from,
                        .forward = forward,
                        .right   = right * edge * float(camera.width) / float(camera.height),
                        .up      = glm::cross(right, forward) * edge,
                        .slots   = count,
                        .width   = static_cast<uint32_t>(camera.width),
                        .height  = static_cast<uint32_t>(camera.height)};
    d.gpu.Run(d.look, &step, sizeof step, Groups(count));
    std::vector<gpu::Seen> met(count);
    d.gpu.Read(hits, met.data(), count * sizeof(gpu::Seen));
    d.gpu.Free(hits);
    std::vector<Place> places(count);
    seen.assign(count, 0);
    for (uint32_t i = 0; i < count; ++i) {
        if (!met[i].hit) continue;
        seen[i]   = 1;
        places[i] = {met[i].spot.at, met[i].spot.normal, met[i].spot.face};
    }
    return places;
}

std::vector<Meeting> Tracer::Around(const glm::vec3& from, int width, int height) {
    Data&                  d     = *data_;
    const uint32_t         count = static_cast<uint32_t>(width * height);
    auto                   hits  = d.gpu.Make(count * sizeof(gpu::Seen));
    const gpu::LookStep    step{.scene = d.world.address, .seen = hits.address, .from = from, .slots = count, .width = static_cast<uint32_t>(width), .height = static_cast<uint32_t>(height), .around = 1};
    std::vector<gpu::Seen> met(count);
    d.gpu.Run(d.look, &step, sizeof step, Groups(count));
    d.gpu.Read(hits, met.data(), count * sizeof(gpu::Seen));
    d.gpu.Free(hits);
    std::vector<Meeting> out(count);
    for (uint32_t i = 0; i < count; ++i) {
        out[i].albedo = met[i].albedo, out[i].glow = met[i].glow, out[i].met = met[i].hit != 0;
        if (met[i].hit) out[i].place = {met[i].spot.at, met[i].spot.normal, met[i].spot.face};
    }
    return out;
}

Sight Tracer::See(std::span<const glm::vec3> points, int tile, float farthest, bool things) {
    Data&          d      = *data_;
    const uint32_t texels = static_cast<uint32_t>(tile * tile);
    constexpr uint32_t kMostTexels = 1u << 22;  // 64 MB
    const size_t   most   = std::max(kMostTexels / texels, 1u);
    Sight          out;
    out.reach.resize(points.size() * texels), out.inside.resize(points.size()), out.leaves.resize(points.size());
    for (size_t first = 0; first < points.size(); first += most) {
        const uint32_t    count = static_cast<uint32_t>(std::min(points.size() - first, most)), slots = count * texels;
        std::vector<vec4> read(slots);
        auto              from = d.gpu.Make(std::vector<vec3>(points.begin() + static_cast<std::ptrdiff_t>(first), points.begin() + static_cast<std::ptrdiff_t>(first + count))), to = d.gpu.Make(slots * sizeof(vec4));
        gpu::SightStep    step{.scene = d.world.address, .points = from.address, .sights = to.address, .tile = static_cast<uint32_t>(tile), .farthest = farthest, .things = things ? 1u : 0u};
        for (constexpr uint32_t kStep = 1u << 18; step.firstSlot < slots; step.firstSlot += kStep) {
            step.slots = std::min(slots - step.firstSlot, kStep);
            d.spent.seconds += d.gpu.Run(d.sight, &step, sizeof step, Groups(step.slots));
            d.spent.rays += uint64_t{step.slots} * (things ? 8 : 4);
        }
        d.gpu.Read(to, read.data(), slots * sizeof(vec4));
        d.gpu.Free(from), d.gpu.Free(to);
        for (uint32_t i = 0; i < slots; ++i) {
            out.reach[first * texels + i] = vec2(read[i]);
            out.inside[first + i / texels] += read[i].z / static_cast<float>(texels);
            out.leaves[first + i / texels] += read[i].w / static_cast<float>(texels);
        }
    }
    return out;
}

}  // namespace se::bake
