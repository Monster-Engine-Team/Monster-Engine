#include "engine/lightbake/Bake.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <map>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

using glm::dvec3;

namespace {

// Asks for the light of each range with the paths of its level.
std::vector<Arriving> ByLevel(const AskArriving& light, const Unwrap& unwrap, const std::vector<Place>& places, const std::vector<Range>& ranges, const std::vector<uint32_t>& mesh, uint32_t run, int rays) {
    std::map<uint32_t, std::vector<uint32_t>> groups;  // by how many times the paths
    for (uint32_t i = 0; i < ranges.size(); ++i) {
        const int level = static_cast<int>(std::lround(std::log2(unwrap.Density(mesh[i]) / unwrap.texelsPerMetre)));
        uint32_t  times = 1;
        for (int l = 0; l < level; ++l) times *= static_cast<uint32_t>(rays);
        groups[times].push_back(i);
    }
    std::vector<Arriving> all(ranges.size());
    for (const auto& [times, members] : groups) {
        std::vector<Range> some;
        for (uint32_t i : members) some.push_back(ranges[i]);
        const std::vector<Arriving> got = light(places, some, run, times);
        for (size_t i = 0; i < members.size(); ++i) all[members[i]] = got[i];
    }
    return all;
}

}  // namespace

Baked BakeMap(const Scene& given, const AskArriving& light, const BakeAsk& ask) {
    Scene whole = given;
    for (size_t m = 0; m < whole.meshes.size(); ++m) whole.meshes[m].source = static_cast<int>(m);
    Baked      out;
    auto       last = std::chrono::steady_clock::now();
    const auto done = [&](const char* what) {
        const auto now = std::chrono::steady_clock::now();
        if (ask.told) ask.told(what, std::chrono::duration<double>(now - last).count(), out);
        last = std::chrono::steady_clock::now();
    };
    std::vector<uint8_t> byVertex;
    // (A mesh that gets no light goes with those that are not in the map: neither is cut or laid out.)
    for (const Mesh& mesh : whole.meshes) byVertex.push_back(!mesh.mapped || (ask.fine > 0.0f && FinerThanTexels(mesh, ask.texelsPerMetre, ask.fine)));
    out.drawn = ask.cut ? CutAtWalls(whole, Bvh(whole, false), ask.texelsPerMetre, ask.filter, byVertex, &out.cut) : whole;
    done("cut");
    std::vector<float> density;
    if (ask.near && ask.levels.finest + ask.levels.coarser > 0) {
        out.drawn = CutByLevels(out.drawn, ask.near, ask.glimpse, ask.texelsPerMetre, ask.levels, byVertex, density, &out.levels);
        done("levels");
    }
    const Scene& scene = out.drawn;
    const Bvh    bvh(scene, false);  // what stands in a case of glass is not inside it
    out.file.room   = scene.name;
    out.file.unwrap = MakeUnwrap(scene, {.texelsPerMetre = ask.texelsPerMetre, .filter = ask.filter, .byVertex = byVertex, .density = density}, &out.layout);
    done("unwrap");
    const Unwrap&   unwrap    = out.file.unwrap;
    out.placement             = PlaceTexels(scene, unwrap, bvh, ask.filter, ask.placement);
    const Placement& placement = out.placement;
    out.vertices = PlaceVertices(scene, unwrap, bvh, ask.placement);
    done("place");
    out.file.meshes = scene.meshes;
    if (ask.seams) out.seams = FindSeams(scene, unwrap, bvh, placement, ask.filter);
    done("seams");
    const auto            charts = ChartsOf(unwrap);
    std::vector<uint32_t> meshOfChart(static_cast<size_t>(out.layout.charts), 0), meshOf;
    for (uint32_t m = 0; m < charts.size(); ++m)
        for (int c : charts[m])
            if (c >= 0) meshOfChart[c] = m;
    for (int c : placement.chart) meshOf.push_back(meshOfChart[c]);
    if (ask.keep) {
        const auto            answers = light(placement.texels.places, placement.texels.ranges, 0, 0);
        std::vector<Arriving> atVertices;
        if (!out.vertices.ranges.empty()) atVertices = light(out.vertices.places, out.vertices.ranges, 0, 0);
        std::vector<uint8_t> locked;
        Lightmap             first = Gather(unwrap, placement, answers, bvh, ask.filter, ask.gather, nullptr, &locked);
        first.vertices             = GatherVertices(scene, unwrap, out.vertices, atVertices, ask.gather.dropInside);
        ask.keep(scene, unwrap, first, locked);
        done("first");
    }
    for (int run = 0; run < ask.runs; ++run) {
        const std::vector<Arriving> answers = ByLevel(light, unwrap, placement.texels.places, placement.texels.ranges, meshOf, static_cast<uint32_t>(run), ask.levels.rays);
        std::vector<Arriving> atVertices;
        if (!out.vertices.ranges.empty()) atVertices = light(out.vertices.places, out.vertices.ranges, static_cast<uint32_t>(run), 1);
        done("trace");
        out.each.push_back(Gather(unwrap, placement, answers, bvh, ask.filter, ask.gather, &out.file.normal, &out.locked, &out.gather));
        out.each.back().vertices = GatherVertices(scene, unwrap, out.vertices, atVertices, ask.gather.dropInside);
        if (!ask.keepPlaces && run + 1 == ask.runs) Drop(out.placement.texels.places), Drop(out.vertices.places);
        done("gather");
        if (ask.seams || ask.settle.fit) out.settle = Settle(placement, answers, out.seams, ask.filter, out.each.back(), out.locked, ask.settle);
        done("settle");
    }
    out.file.map = out.each[0];
    const auto mean = [&](const auto& listOf) {
        auto& to = listOf(out.file.map);
        Parallel(to.size(), [&](size_t i) {
            Arriving sum;
            for (Lightmap& m : out.each) {
                const Arriving& one = listOf(m)[i];
                sum.light += one.light / static_cast<float>(ask.runs);
                for (size_t k = 0; k < sum.radiance.size(); ++k) sum.radiance[k] += one.radiance[k] / static_cast<float>(ask.runs);
                sum.inside += one.inside / static_cast<float>(ask.runs);
            }
            to[i] = sum;
        });
    };
    if (ask.runs > 1) {
        mean([](Lightmap& m) -> auto& { return m.texels; });
        for (size_t k = 0; k < out.file.map.vertices.size(); ++k) mean([k](Lightmap& m) -> auto& { return m.vertices[k]; });
    }
    return out;
}

std::vector<vec4> LightOnGlowing(const Scene& scene, Tracer& tracer, uint32_t paths) {
    constexpr int         kPoints   = 16;
    constexpr float       kMostBack = 0.15f;  // of its glow
    std::vector<vec4>     out;
    std::vector<Place>    places;
    std::vector<Range>    ranges;
    std::vector<uint32_t> of;
    std::vector<vec3>     most;
    for (uint32_t m = 0; m < scene.meshes.size(); ++m) {
        const Mesh&     mesh  = scene.meshes[m];
        const Material& looks = scene.materials[mesh.material];
        for (uint32_t t = 0; t * 3 + 2 < mesh.index.size(); ++t, out.emplace_back(0.0f)) {
            if (mesh.mapped || looks.glow == vec3(0.0f)) continue;
            const vec3 a = mesh.position[mesh.index[t * 3]], across = glm::cross(mesh.position[mesh.index[t * 3 + 1]] - a, mesh.position[mesh.index[t * 3 + 2]] - a);
            if (!(glm::dot(across, across) > 0.0f)) continue;
            ranges.push_back({static_cast<uint32_t>(places.size()), kPoints}), of.push_back(static_cast<uint32_t>(out.size())), most.push_back(kMostBack * looks.glow / glm::max(looks.albedo, vec3(1e-3f)));
            for (int i = 0; i < kPoints; ++i) {
                const float root = std::sqrt((static_cast<float>(i / 4) + 0.5f) / 4.0f), along = (static_cast<float>(i % 4) + 0.5f) / 4.0f;
                places.push_back(RawPlace(scene, {m, t, root * along, 1.0f - root}));
            }
        }
    }
    if (ranges.empty()) return {};
    const auto got = tracer.Trace(places, ranges, {.paths = paths, .seed = 79, .batches = 1});
    for (size_t i = 0; i < got.size(); ++i)
        if (got[i].arriving.inside < 0.5f && Luminance(got[i].arriving.light) <= Luminance(most[i])) out[of[i]] = vec4(got[i].arriving.light, 1.0f);
    return out;
}

KnownLight KnownOf(const Scene& drawn, const Unwrap& unwrap, const Lightmap& map, const std::vector<uint8_t>& locked) {
    KnownLight known{.width = map.width, .height = map.height, .nearest = 1.0f / unwrap.texelsPerMetre};
    for (size_t m = 0; m < unwrap.meshes.size(); ++m) {
        const UnwrappedMesh& mesh = unwrap.meshes[m];
        const bool           none = m < drawn.meshes.size() && !drawn.meshes[m].mapped;
        for (uint32_t v : mesh.index) known.corners.push_back(none ? vec3(0.0f, 0.0f, -2.0f) : mesh.byVertex ? glm::max(map.vertices[m][v].light, vec3(0.0f)) : vec3(mesh.uv[v], -1.0f));
    }
    known.texels.resize(map.texels.size());
    Parallel(known.texels.size(), [&](size_t i) { known.texels[i] = vec4(map.texels[i].light, map.filled[i] == 1 && (locked.empty() || !locked[i]) ? 1.0f : 0.0f); });
    return known;
}

std::vector<vec3> PictureOf(const Scene& scene, const Bvh& bvh, const Unwrap& unwrap, std::span<const Lightmap> maps, Filter filter) {
    const Camera&     camera = scene.camera;
    const size_t      pixels = static_cast<size_t>(camera.width) * camera.height;
    const dvec3       from = camera.from, forward = glm::normalize(dvec3(camera.at) - from), right = glm::normalize(glm::cross(forward, dvec3(0, 1, 0))), up = glm::cross(right, forward);
    const double      tall = std::tan(glm::radians(double(camera.fov)) / 2.0), wide = tall * camera.width / camera.height;
    std::vector<vec3> picture(pixels * maps.size(), vec3(std::numeric_limits<float>::quiet_NaN()));
    Parallel(pixels, [&](size_t i) {
        const double x = 2.0 * (double(i % camera.width) + 0.5) / camera.width - 1.0, y = 1.0 - 2.0 * (double(i / camera.width) + 0.5) / camera.height;
        Hit          hit;
        if (!bvh.Closest(from, glm::normalize(forward + x * wide * right + y * tall * up), 0.0, 1e30, hit)) return;
        for (size_t m = 0; m < maps.size(); ++m) picture[m * pixels + i] = ReadLight(unwrap, maps[m], {hit.mesh, hit.triangle, static_cast<float>(hit.u), static_cast<float>(hit.v)}, filter);
    });
    return picture;
}

}  // namespace se::bake
