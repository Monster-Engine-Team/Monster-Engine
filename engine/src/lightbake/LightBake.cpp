#include "engine/lightbake/LightBake.h"

#include <algorithm>
#include <chrono>
#include <gtc/packing.hpp>
#include <memory>
#include <stdexcept>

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

Baked LightOf(const Scene& scene, const BakeSettings& settings, std::vector<BakeStep>& steps) {
    Tracer                  tracer(scene);
    std::unique_ptr<Tracer> recalling;  // once there is a first light: its paths end on it
    BakeAsk                 ask;
    ask.texelsPerMetre = settings.texelsPerMetre;
    ask.levels.finest  = settings.levels;
    ask.settle.passes  = settings.settlePasses;
    ask.settle.rounds  = settings.settleRounds;
    ask.told           = [&](const char* done, double seconds, const Baked&) { steps.push_back({done, seconds}); };
    ask.near           = [&](std::span<const Place> places) { return tracer.Near(places); };
    ask.glimpse        = [&](std::span<const Place> places) {
        std::vector<float> light;
        for (const Traced& t : tracer.Trace(places, OneEach(places.size()), {.paths = settings.glimpsePaths, .seed = 77, .batches = 1, .straight = settings.straight})) light.push_back(Luminance(t.arriving.light));
        return light;
    };
    if (settings.firstPaths)
        ask.keep = [&](const Scene& drawn, const Unwrap& unwrap, const Lightmap& first, const std::vector<uint8_t>& locked) {
            recalling = std::make_unique<Tracer>(drawn);
            recalling->Recall(KnownOf(drawn, unwrap, first, locked));
        };
    // `times` 0 is the first look. It holds all the light, or what paths end on would lack the sun.
    const AskArriving arriving = [&](std::span<const Place> places, std::span<const Range> ranges, uint32_t run, uint32_t times) {
        const uint32_t paths = times ? settings.paths * times : settings.firstPaths;
        const auto     got   = (recalling ? *recalling : tracer).Trace(places, ranges, {.paths   = std::min(paths, settings.mostPaths),
                                                                                     .seed    = times ? 1000 + run + 7919 * (times - 1) : 77,
                                                                                     .batches = 1,
                                                                                     .straight = settings.straight || !times,
                                                                                     .bounces = std::max(settings.bounces, 1u),
                                                                                     .recall  = recalling != nullptr});
        std::vector<Arriving> out(got.size());
        std::ranges::transform(got, out.begin(), &Traced::arriving);
        return out;
    };
    return BakeMap(scene, arriving, ask);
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
        Scene whole = scene;
        for (size_t m = 0; m < whole.meshes.size(); ++m) whole.meshes[m].source = static_cast<int>(m);
        const Baked light = LightOf(whole, settings, report.steps);
        const auto  start = std::chrono::steady_clock::now();
        baked             = Stored(scene, light, settings.lean);
        report.steps.push_back({"pack", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()});
    } catch (const std::exception& failed) {
        report.failed = failed.what();
    }
    return report.failed.empty();
}

}  // namespace se::bake
