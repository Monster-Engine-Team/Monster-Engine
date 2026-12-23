#pragma once
// From the traced answers to a map that can be read: one value a texel, the texels around each chart,
// the seams.
#include <span>

#include "engine/lightbake/Placement.h"
#include "engine/lightbake/Solve.h"

namespace se::bake {

struct GatherAsk {
    // A texel that is read from both sides of something that stands on its surface can hold the light of
    // one. A side less open than the share `seen` of the most open one is a gap behind something, and
    // does not count. Of the rest the darker wins, where it has less than the share `leak` of the light.
    bool  darker     = true;
    float leak       = 0.25f;
    float seen       = 0.2f;
    bool  dropInside = true;  // an answer whose rays mostly met back faces is thrown away
};

struct GatherCount {
    size_t traced = 0, thrown = 0, darkened = 0, copied = 0;
    size_t given = 0;  // of those copied, the ones with an answer of their own from the less open side
};

// `answers`: one for each range of the placement. `normal`: the mean normal of each texel's points.
// `locked`: the texels that hold what the other side of a wall may see.
Lightmap Gather(const Unwrap& unwrap, const Placement& placement, std::span<const Arriving> answers, const Bvh& bvh, Filter filter, const GatherAsk& ask = {},
                std::vector<vec3>* normal = nullptr, std::vector<uint8_t>* locked = nullptr, GatherCount* count = nullptr);

// Two charts that meet along a line where the surface goes on without a crease: both sides, read at
// the same points.
struct SeamPoint {
    vec2 a, b;  // uv on either side
    vec3 at;
};
std::vector<SeamPoint> FindSeams(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, const Placement& placement, Filter filter);

struct SettleAsk {
    // A texel holds the mean light of what it covers, but what is seen there is the filter's mix of it
    // and its neighbours. With `fit` the texels become what makes that mix have the traced mean.
    bool  fit    = true;
    bool  limit  = true;    // no texel goes past what its neighbours were traced: or the light rings beside a sharp shadow
    float pull   = 32.0f;   // the seams' weight against the traced means
    float keep   = 0.4f;    // a traced texel's weight for staying as it is
    float copied = 0.02f;   // a copied one's
    int   passes = 4;      // the most, each round
    int   rounds = 24;     // the most
    float enough = 1e-3f;  // of what is left to settle, where it ends
};
struct SettleReport {
    size_t seams = 0;  // points
    size_t dark  = 0;  // left as they are: one side dark, the other lit
    // Across the seams, a share of the brighter side or of 1 % of the map's mean: the mean and the 95th percentile.
    SolveReport solve;
    double meanBefore = 0.0, meanAfter = 0.0, worstBefore = 0.0, worstAfter = 0.0;
};
// Changes the texels by least squares, so that the filter reads the traced means over the texels and
// the same light on both sides of each seam.
SettleReport Settle(const Placement& placement, std::span<const Arriving> answers, std::vector<SeamPoint> seams, Filter filter, Lightmap& map, const std::vector<uint8_t>& locked,
                    const SettleAsk& ask = {});

inline vec3 ReadLight(const Lightmap& map, const vec2& uv, Filter filter) {
    const Taps taps = TapsAt(uv, map.width, map.height, filter);
    vec3       sum(0.0f);
    for (int i = 0; i < taps.count; ++i) sum += taps.weight[i] * map.texels[static_cast<size_t>(taps.y[i]) * map.width + taps.x[i]].light;
    return sum;
}

// The light seen at a point of the scene, from the map or from the vertices.
inline vec3 ReadLight(const Unwrap& unwrap, const Lightmap& map, const SurfacePoint& on, Filter filter) {
    const UnwrappedMesh& mesh = unwrap.meshes[on.mesh];
    const uint32_t*      v    = &mesh.index[on.triangle * 3];
    const float          w    = 1.0f - on.u - on.v;
    if (mesh.byVertex) {
        const auto& light = map.vertices[on.mesh];
        return w * light[v[0]].light + on.u * light[v[1]].light + on.v * light[v[2]].light;
    }
    return ReadLight(map, w * mesh.uv[v[0]] + on.u * mesh.uv[v[1]] + on.v * mesh.uv[v[2]], filter);
}

}  // namespace se::bake
