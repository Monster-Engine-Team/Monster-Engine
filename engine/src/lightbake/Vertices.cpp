#include "engine/lightbake/Vertices.h"

#include <algorithm>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

using glm::dvec3;

namespace {

double AreaOf(const Mesh& mesh, size_t triangle) {
    const dvec3 a = mesh.position[mesh.index[triangle * 3]];
    return 0.5 * glm::length(glm::cross(dvec3(mesh.position[mesh.index[triangle * 3 + 1]]) - a, dvec3(mesh.position[mesh.index[triangle * 3 + 2]]) - a));
}

void Add(Arriving& to, const Arriving& from, float weight) {
    to.light += weight * from.light;
    for (size_t k = 0; k < to.radiance.size(); ++k) to.radiance[k] += weight * from.radiance[k];
    to.inside += weight * from.inside;
}

}  // namespace

bool FinerThanTexels(const Mesh& mesh, float texelsPerMetre, float longest) {
    double       all = 0.0, fine = 0.0;
    const double limit = longest / texelsPerMetre;
    for (size_t t = 0; t * 3 + 2 < mesh.index.size(); ++t) {
        const double area = AreaOf(mesh, t);
        const vec3   p[3] = {mesh.position[mesh.index[t * 3]], mesh.position[mesh.index[t * 3 + 1]], mesh.position[mesh.index[t * 3 + 2]]};
        all += area;
        if (std::max({glm::distance(p[0], p[1]), glm::distance(p[1], p[2]), glm::distance(p[2], p[0])}) <= limit) fine += area;
    }
    return all > 0.0 && fine >= 0.8 * all;
}

VertexPlacement PlaceVertices(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, const PlacementAsk& ask) {
    VertexPlacement  out;
    constexpr size_t kPoints = 8;
    for (uint32_t m = 0; m < unwrap.meshes.size(); ++m) {
        if (!unwrap.meshes[m].byVertex || !scene.meshes[m].mapped) continue;
        const Mesh&                                 mesh = scene.meshes[m];
        std::vector<std::vector<SurfacePoint>> around(mesh.position.size());
        for (uint32_t t = 0; t * 3 + 2 < mesh.index.size(); ++t) {
            if (!(AreaOf(mesh, t) > 0.0)) continue;
            constexpr float kNear = 0.8f, kFar = 0.1f;
            const vec2      at[3] = {{kFar, kFar}, {kNear, kFar}, {kFar, kNear}};
            for (int k = 0; k < 3; ++k) around[mesh.index[t * 3 + k]].push_back({m, t, at[k].x, at[k].y});
        }
        std::vector<std::vector<Place>> found(mesh.position.size());
        Parallel(found.size(), [&](size_t v) {
            const auto&  points = around[v];
            const size_t count  = std::min(kPoints, points.size());
            for (size_t i = 0; i < count; ++i) {
                Place place;
                if (!PlaceAt(scene, bvh, points[i * points.size() / count], ask, place)) continue;
                const bool lifted = place.face == place.normal;
                place.normal      = mesh.normal[v];
                if (lifted) place.face = place.normal;
                found[v].push_back(place);
            }
        });
        for (uint32_t v = 0; v < found.size(); ++v) {
            if (found[v].empty()) {
                out.buried += !around[v].empty();
                continue;
            }
            out.mesh.push_back(m), out.vertex.push_back(v);
            out.ranges.push_back({static_cast<uint32_t>(out.places.size()), static_cast<uint32_t>(found[v].size())});
            out.places.insert(out.places.end(), found[v].begin(), found[v].end());
        }
    }
    return out;
}

std::vector<std::vector<Arriving>> GatherVertices(const Scene& scene, const Unwrap& unwrap, const VertexPlacement& placement, std::span<const Arriving> answers, bool dropInside) {
    std::vector<std::vector<Arriving>> out;
    if (placement.ranges.empty()) return out;
    out.resize(unwrap.meshes.size());
    std::vector<std::vector<uint8_t>> has(unwrap.meshes.size());
    for (size_t m = 0; m < out.size(); ++m)
        if (unwrap.meshes[m].byVertex && scene.meshes[m].mapped) out[m].resize(scene.meshes[m].position.size()), has[m].resize(out[m].size(), 0);
    for (size_t i = 0; i < answers.size(); ++i) {
        if (dropInside && answers[i].inside > 0.5f) continue;
        out[placement.mesh[i]][placement.vertex[i]] = answers[i];
        has[placement.mesh[i]][placement.vertex[i]] = 1;
    }
    Parallel(out.size(), [&](size_t m) {
        const Mesh& mesh = scene.meshes[m];
        while (!out[m].empty()) {
            std::vector<Arriving> sum(out[m].size());
            std::vector<int>      count(out[m].size(), 0);
            for (size_t i = 0; i + 2 < mesh.index.size(); i += 3)
                for (int k = 0; k < 3; ++k)
                    for (int o = 1; o < 3; ++o) {
                        const uint32_t to = mesh.index[i + k], from = mesh.index[i + (k + o) % 3];
                        if (!has[m][to] && has[m][from]) Add(sum[to], out[m][from], 1.0f), ++count[to];
                    }
            bool more = false;
            for (size_t v = 0; v < sum.size(); ++v)
                if (count[v]) out[m][v] = {}, Add(out[m][v], sum[v], 1.0f / static_cast<float>(count[v])), has[m][v] = 1, more = true;
            if (!more) break;
        }
    }, 1);
    return out;
}

}  // namespace se::bake
