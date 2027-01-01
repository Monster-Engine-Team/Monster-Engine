#include "engine/lightbake/LightBake.h"

#include <algorithm>
#include <chrono>
#include <gtc/packing.hpp>
#include <stdexcept>
#include <optional>
#include <string_view>

#include "engine/lightbake/Bake.h"
#include "engine/lightbake/Parallel.h"
#include "engine/lightbake/Reader.h"
#include "engine/lightbake/Scatter.h"

namespace se::bake {

void CheckScene(const Scene& scene) {
    size_t triangles = 0;
    for (const Mesh& m : scene.meshes) {
        const size_t vertices = m.position.size();
        const auto   whole    = [&] {
            return m.material >= 0 && m.material < static_cast<int>(scene.materials.size()) && m.normal.size() == vertices && m.uv.size() == vertices && m.index.size() % 3 == 0 &&
                   std::ranges::all_of(m.index, [&](uint32_t i) { return i < vertices; });
        };
        if (!whole()) throw std::runtime_error("The mesh \"" + m.name + "\" needs a material of the scene, a normal and a uv for each position, and indices that point at them");
        triangles += m.index.size() / 3;
    }
    if (!triangles) throw std::runtime_error("The scene has no triangles");
}

namespace {

// How many times the paths of its first look each range takes: 1, 2, 4, 8 or 16. By how far off it and those
// beside it in the list are: by its own alone, one that happened to miss something bright would think it is
// done; without its own, one that happened to meet it would keep the spot.
std::vector<uint32_t> TimesNeeded(const std::vector<Traced>& got, float noise) {
    constexpr size_t      kBeside = 6;
    double                mean    = 0.0;
    std::vector<double>   light(got.size()), square(got.size());
    std::vector<uint32_t> times(got.size(), 1);
    for (size_t i = 0; i < got.size(); ++i) {
        const double off = Luminance(got[i].error);
        light[i] = Luminance(got[i].arriving.light), square[i] = off * off;
        mean += light[i] / static_cast<double>(got.size());
    }
    for (size_t i = 0; i < got.size(); ++i) {
        double       lights = 0.0, squares = 0.0, count = 0.0;
        const size_t last = std::min(i + kBeside + 1, got.size());
        for (size_t k = i - std::min(i, kBeside); k < last; ++k)
            lights += light[k], squares += square[k], ++count;
        const double allowed = noise * std::max(lights / count, 0.01 * mean);  // where there is next to no light it does not show
        while (times[i] < 16 && squares / count > allowed * allowed * times[i]) times[i] *= 2;
    }
    return times;
}

// In how many parts to trace each run of this many ranges, to keep the card busy.
uint32_t PartsFor(size_t ranges, uint32_t paths) {
    constexpr size_t kAtOnce = 1 << 16;
    uint32_t         parts   = 1;
    while (parts < 64 && paths % (parts * 2) == 0 && ranges * parts < kAtOnce) parts *= 2;
    return parts;
}

Baked LightOf(const Scene& scene, const BakeSettings& settings, std::vector<BakeStep>& steps) {
    std::optional<Tracer> tracing(std::in_place, scene);
    Tracer& tracer = *tracing;
    bool    known = false;  // there is a first light: paths end on it
    BakeAsk ask;
    ask.texelsPerMetre = settings.texelsPerMetre;
    ask.levels.finest  = settings.levels;
    ask.levels.coarser = settings.coarser;
    ask.settle.passes  = settings.settlePasses;
    ask.settle.rounds  = settings.settleRounds;
    ask.keepPlaces     = false;
    ask.placement.maxPoints = settings.maxPlacementPoints;
    ask.told = [&](const char* done, double seconds, const Baked&) {
        steps.push_back({done, seconds});
        // The single run has finished tracing. Release its GPU scene before allocating the seam solver.
        if (ask.runs == 1 && std::string_view(done) == "trace") tracing.reset();
    };
    ask.near           = [&](std::span<const Place> places) { return tracer.Near(places); };
    ask.glimpse        = [&](std::span<const Place> places) {
        std::vector<float> light;
        for (const Traced& t : tracer.Trace(places, OneEach(places.size()), {.paths = settings.glimpsePaths, .seed = 77, .batches = 1, .straight = settings.straight})) light.push_back(Luminance(t.arriving.light));
        return light;
    };
    if (settings.firstPaths)
        ask.keep = [&](const Scene& drawn, const Unwrap& unwrap, const Lightmap& first, const std::vector<uint8_t>& locked) {
            KnownLight light = KnownOf(drawn, unwrap, first, locked);
            light.glowing    = LightOnGlowing(scene, tracer, 32 * settings.firstPaths);
            tracer.Recall(drawn, light);
            known = true;
        };
    // `times` 0 is the first look. It holds all the light, or what paths end on would lack the sun.
    const AskMeasured arriving = [&](std::span<const Place> places, std::span<const Range> ranges, uint32_t run, uint32_t times, std::span<float> variance) {
        const bool     evens = times && settings.noise > 0.0f;
        const uint32_t paths = std::min(times ? settings.paths * times : settings.firstPaths, settings.mostPaths);
        TraceAsk       how{.paths    = paths,
                           .seed     = times ? 1000 + run + 7919 * (times - 1) : 77,
                           .batches  = evens ? 4u : 1u,
                           .straight = settings.straight || !times,
                           .bounces  = std::max(settings.bounces, 1u),
                           .recall   = known};
        const auto            got = tracer.Trace(places, ranges, how);
        std::vector<Arriving> out(got.size());
        std::ranges::transform(got, out.begin(), &Traced::arriving);
        if (!evens) return out;
        for (size_t i = 0; i < variance.size(); ++i) {
            const float error = Luminance(got[i].error);
            variance[i] = error * error;
        }
        const std::vector<uint32_t> needed = TimesNeeded(got, settings.noise);
        how.batches                        = 1;
        for (uint32_t all = 2; all <= 16; all *= 2) {
            std::vector<Range>    some;
            std::vector<uint32_t> members;
            for (uint32_t i = 0; i < needed.size(); ++i)
                if (needed[i] == all) some.push_back(ranges[i]), members.push_back(i);
            how.paths = std::min(paths * (all - 1), settings.mostPaths - std::min(paths, settings.mostPaths));
            if (some.empty() || !how.paths) continue;
            how.seed += 104729;
            how.parts = PartsFor(some.size(), how.paths);
            const auto  more  = tracer.Trace(places, some, how);
            const float share = static_cast<float>(how.paths) / static_cast<float>(how.paths + paths);
            for (size_t i = 0; i < members.size(); ++i) {
                Arriving&       to  = out[members[i]];
                const Arriving& one = more[i].arriving;
                if (!variance.empty()) {
                    // Independent extra paths reduce variance. Also use the disagreement between
                    // the runs when the first one happened to miss a small light entirely.
                    const float delta = Luminance(to.light - one.light);
                    variance[members[i]] = (1.0f - share) * (0.75f * variance[members[i]] + 0.25f * share * delta * delta);
                }
                to.light            = glm::mix(to.light, one.light, share);
                for (size_t k = 0; k < to.radiance.size(); ++k) to.radiance[k] = glm::mix(to.radiance[k], one.radiance[k], share);
                to.inside = glm::mix(to.inside, one.inside, share);
            }
        }
        return out;
    };
    return BakeMeasuredMap(scene, arriving, ask);
}

constexpr float kMostHalf = 65504.0f;

glm::u16vec4 LightTexel(const vec3& light, bool there) {
    return glm::packHalf(vec4(glm::min(light, vec3(kMostHalf)), there ? 1.0f : 0.0f));
}
BakedTexture Stored(const Texture& t) {
    return {t.width, t.height, t.texels};
}

BakedScene Stored(const Scene& scene, const Baked& b, BakedLean lean) {
    const Packed packed = Pack(b.file, static_cast<Format>(lean), Turn::Curved, Lean::Fitted, b.drawn.meshes);  // both enums have the same numbers
    const int    maps   = BakedLeanMaps(lean);
    BakedScene   out;
    out.name = scene.name;
    for (const Material& m : scene.materials) out.materials.push_back({m.name, m.albedo, m.glow, m.texture, m.cutout});
    for (const Texture& t : scene.textures) out.textures.push_back(Stored(t));
    out.sky  = Stored(scene.sky);
    out.from = scene.camera.from, out.at = scene.camera.at, out.fov = scene.camera.fov;

    out.width = packed.width, out.height = packed.height, out.lean = lean;
    out.light.resize(packed.light.size());
    for (int k = 0; k < maps; ++k) out.leanMaps[k].resize(packed.light.size());
    Parallel(packed.light.size(), [&](size_t i) {
        out.light[i] = LightTexel(packed.light[i], b.file.map.filled[i] != 0);
        for (int k = 0; k < maps; ++k) out.leanMaps[k][i] = glm::packUnorm<uint8_t>(packed.lean[k][i]);
    });

    for (size_t m = 0; m < b.drawn.meshes.size(); ++m) {
        const Mesh&          mesh = b.drawn.meshes[m];
        const UnwrappedMesh& map  = b.file.unwrap.meshes[m];
        if (!mesh.mapped) continue;
        BakedMesh&           to   = out.meshes.emplace_back();
        to.name = mesh.name, to.material = mesh.material, to.source = mesh.source, to.index = map.index, to.lightUv = map.uv;
        for (uint32_t v : map.source) to.position.push_back(mesh.position[v]), to.normal.push_back(mesh.normal[v]), to.uv.push_back(mesh.uv[v]);
        if (!map.byVertex) continue;
        for (const PackedTexel& t : packed.vertices[m]) {
            to.vertexLight.push_back(LightTexel(t.light, true));
            for (int k = 0; k < maps; ++k) to.vertexLean[k].push_back(glm::packUnorm<uint8_t>(t.lean[k]));
        }
    }
    return out;
}

}  // namespace

bool Bake(const Scene& scene, const BakeSettings& settings, BakedScene& baked, BakeReport& report) {
    report = {};
    try {
        CheckScene(scene);
        if (std::ranges::none_of(scene.meshes, [](const Mesh& m) { return m.mapped && !m.index.empty(); })) throw std::runtime_error("The scene has no triangles to bake");
        const Baked light = LightOf(scene, settings, report.steps);
        const auto  start = std::chrono::steady_clock::now();
        baked             = Stored(scene, light, settings.lean);
        report.steps.push_back({"pack", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()});
    } catch (const std::exception& failed) {
        report.failed = failed.what();
    }
    return report.failed.empty();
}

}  // namespace se::bake
