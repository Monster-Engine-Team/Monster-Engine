#include "engine/lightbake/Cut.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

#include "engine/lightbake/Parallel.h"
#include "engine/lightbake/Placement.h"

namespace se::bake {

using glm::dvec3;

namespace {

// The middle of a thin wall, where it crosses a chart.
struct Middle {
    dvec3  normal, along;
    double offset = 0.0, from = 1e30, to = -1e30;  // the stretch along the chart where it matters
};

dvec3 FaceOf(const Scene& scene, const Hit& hit) {
    const Mesh& m = scene.meshes[hit.mesh];
    const dvec3 a = m.position[m.index[hit.triangle * 3]];
    return glm::normalize(glm::cross(dvec3(m.position[m.index[hit.triangle * 3 + 1]]) - a, dvec3(m.position[m.index[hit.triangle * 3 + 2]]) - a));
}

// A mesh while it is cut. `part` says which chart a triangle was of and on which sides it ended up.
struct Cutting {
    Mesh                      mesh;
    std::vector<int>          chart;
    std::vector<std::string>  part;

    uint32_t Between(uint32_t a, uint32_t b, double t) {
        const auto mix = [&](auto& list) { list.push_back(glm::mix(list[a], list[b], static_cast<float>(t))); };
        mesh.position.push_back(vec3(glm::mix(dvec3(mesh.position[a]), dvec3(mesh.position[b]), t)));
        mix(mesh.normal), mix(mesh.uv);
        if (glm::length(mesh.normal.back()) > 0.0f) mesh.normal.back() = glm::normalize(mesh.normal.back());
        return static_cast<uint32_t>(mesh.position.size()) - 1;
    }

    void Cut(int which, const Middle& wall, double close) {
        std::vector<double> off(mesh.position.size());
        for (size_t v = 0; v < off.size(); ++v) {
            off[v] = glm::dot(dvec3(mesh.position[v]), wall.normal) - wall.offset;
            if (std::abs(off[v]) < close) off[v] = 0.0;
        }
        // New vertices on the edges of the chart that cross. Neighbours that share such an edge get
        // the vertex too, or a gap could open between them.
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> on;
        const size_t                                      triangles = chart.size();
        for (size_t t = 0; t < triangles; ++t)
            for (int k = 0; k < 3 && chart[t] == which; ++k) {
                const uint32_t a = std::min(mesh.index[t * 3 + k], mesh.index[t * 3 + (k + 1) % 3]), b = std::max(mesh.index[t * 3 + k], mesh.index[t * 3 + (k + 1) % 3]);
                if (off[a] * off[b] < 0.0 && !on.contains({a, b})) on[{a, b}] = Between(a, b, off[a] / (off[a] - off[b]));
            }
        off.resize(mesh.position.size(), 0.0);
        std::vector<uint32_t>    index;
        std::vector<int>         charts;
        std::vector<std::string> parts;
        const auto               put = [&](const std::vector<uint32_t>& polygon, size_t t, const char* side) {
            // From a new vertex, so that no triangle has its three corners in a line.
            const size_t first = static_cast<size_t>(std::max_element(polygon.begin(), polygon.end()) - polygon.begin()), n = polygon.size();
            for (size_t i = 1; i + 1 < n; ++i) {
                for (uint32_t v : {polygon[first], polygon[(first + i) % n], polygon[(first + i + 1) % n]}) index.push_back(v);
                charts.push_back(chart[t]);
                parts.push_back(part[t] + side);
            }
        };
        for (size_t t = 0; t < triangles; ++t) {
            std::vector<uint32_t> polygon;
            for (int k = 0; k < 3; ++k) {
                const uint32_t a = mesh.index[t * 3 + k], b = mesh.index[t * 3 + (k + 1) % 3];
                polygon.push_back(a);
                if (const auto found = on.find(std::minmax(a, b)); found != on.end()) polygon.push_back(found->second);
            }
            if (chart[t] != which) {
                put(polygon, t, "");
                continue;
            }
            for (double sign : {-1.0, 1.0}) {
                std::vector<uint32_t> half;
                bool                  inside = false;
                for (uint32_t v : polygon)
                    if (off[v] * sign >= 0.0) half.push_back(v), inside |= off[v] != 0.0;
                if (inside && half.size() > 2) put(half, t, sign < 0.0 ? "-" : "+");
            }
        }
        mesh.index = std::move(index), chart = std::move(charts), part = std::move(parts);
    }
};

}  // namespace

Scene CutAtWalls(const Scene& scene, const Bvh& bvh, float texelsPerMetre, Filter filter, const std::vector<uint8_t>& byVertex, CutCount* count) {
    CutCount        sum;
    const Unwrap    unwrap = MakeUnwrap(scene, {.texelsPerMetre = texelsPerMetre, .filter = filter, .byVertex = byVertex});
    const Placement placed = PlaceTexels(scene, unwrap, bvh, filter, {.points = 16, .nearOnly = true});
    const int       width = unwrap.width, height = unwrap.height, reach = static_cast<int>(Reach(filter));
    const double    shortest = 4.0 / texelsPerMetre;  // of a wall worth a cut

    std::vector<std::vector<uint32_t>> at(static_cast<size_t>(width) * height);
    for (uint32_t i = 0; i < placed.anchor.size(); ++i) at[static_cast<size_t>(placed.texels.y[i]) * width + placed.texels.x[i]].push_back(i);
    // Where a pair of texels sees a wall between them, in the order of the texels: walls are put together in
    // it, or where a cut goes would depend on which thread came first.
    struct Seen {
        size_t first;
        dvec3  normal, along, at;
        double offset, where;
    };
    std::vector<Seen> seen;
    std::mutex        lock;
    Parallel(placed.anchor.size(), [&](size_t i) {
        const int   x = placed.texels.x[i], y = placed.texels.y[i];
        const dvec3 face = placed.anchor[i].face, from = placed.raised[i];
        std::vector<Seen> here;
        for (int dy = -reach; dy <= reach; ++dy)
            for (int dx = -reach; dx <= reach; ++dx) {
                if (x + dx < 0 || y + dy < 0 || x + dx >= width || y + dy >= height) continue;
                for (uint32_t j : at[static_cast<size_t>(y + dy) * width + x + dx]) {
                    if (j <= i || placed.chart[j] != placed.chart[i]) continue;
                    const dvec3  to  = placed.raised[j];
                    const double far = glm::length(to - from);
                    const dvec3  d   = (to - from) / far;
                    Hit          one, other;
                    if (!(far > 0.0) || !bvh.Closest(from, d, 0.0, far, one) || !bvh.Closest(to, -d, 0.0, far, other)) continue;
                    // A wall has two sides that face away from each other, or is one sheet.
                    dvec3 n = FaceOf(scene, one);
                    if (std::abs(glm::dot(n, FaceOf(scene, other))) < 0.99 || std::abs(glm::dot(n, face)) > 0.9) continue;
                    if (n.x < -1e-3 || (std::abs(n.x) <= 1e-3 && (n.y < -1e-3 || (std::abs(n.y) <= 1e-3 && n.z < 0.0)))) n = -n;
                    const dvec3  a = from + one.distance * d, b = to - other.distance * d;
                    const double offset = 0.5 * (glm::dot(n, a) + glm::dot(n, b));
                    const dvec3  along  = glm::normalize(glm::cross(n, face));
                    const double where  = glm::dot(along, 0.5 * (a + b));
                    here.push_back({i, n, along, a, offset, where});
                }
            }
        if (here.empty()) return;
        const std::scoped_lock hold(lock);
        seen.insert(seen.end(), here.begin(), here.end());
    });
    std::stable_sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.first < b.first; });
    std::map<int, std::vector<Middle>> walls;  // by chart
    for (const Seen& s : seen) {
        auto& list  = walls[placed.chart[s.first]];
        auto  found = std::find_if(list.begin(), list.end(), [&](const Middle& w) {
            return glm::dot(w.normal, s.normal) > 0.99999 && std::abs(w.offset - s.offset) < 0.05 / texelsPerMetre + 8.0 * OffsetsAt(vec3(s.at)).lift;
        });
        if (found == list.end()) list.push_back({s.normal, s.along, s.offset}), found = list.end() - 1;
        found->from = std::min(found->from, s.where), found->to = std::max(found->to, s.where);
    }
    std::erase_if(walls, [&](auto& entry) {
        std::erase_if(entry.second, [&](const Middle& w) { return w.to - w.from < shortest; });
        return entry.second.empty();
    });

    Scene      out    = scene;
    const auto charts = ChartsOf(unwrap);
    for (size_t m = 0; m < scene.meshes.size(); ++m) {
        sum.before += static_cast<int>(charts[m].size());
        if (std::none_of(charts[m].begin(), charts[m].end(), [&](int c) { return walls.contains(c); })) continue;
        Cutting cutting{scene.meshes[m], charts[m], std::vector<std::string>(charts[m].size())};
        for (auto& [chart, list] : walls) {
            if (std::find(charts[m].begin(), charts[m].end(), chart) == charts[m].end()) continue;
            std::sort(list.begin(), list.end(), [](const Middle& a, const Middle& b) {
                return std::tuple(std::lround(a.normal.x * 1e3), std::lround(a.normal.y * 1e3), std::lround(a.normal.z * 1e3), a.offset) <
                       std::tuple(std::lround(b.normal.x * 1e3), std::lround(b.normal.y * 1e3), std::lround(b.normal.z * 1e3), b.offset);
            });
            for (const Middle& w : list) cutting.Cut(chart, w, OffsetsAt(vec3(w.normal * w.offset)).clear), ++sum.walls;
        }
        // Each side of a chart that was cut in a mesh of its own; the first keeps the mesh's place.
        std::map<std::pair<int, std::string>, Mesh*> homes;
        std::vector<std::pair<std::string, Mesh>>    made;
        made.reserve(cutting.chart.size());
        const Mesh& source = cutting.mesh;
        std::map<Mesh*, std::map<uint32_t, uint32_t>> moved;
        const auto                                    fresh = [&](const std::string& name) {
            made.push_back({name, Mesh{.name = name, .material = source.material, .smooth = source.smooth, .source = source.source}});
            return &made.back().second;
        };
        for (size_t t = 0; t < cutting.chart.size(); ++t) {
            const auto key = cutting.part[t].empty() ? std::pair(-1, std::string()) : std::pair(cutting.chart[t], cutting.part[t]);
            auto&      home = homes[key];
            if (!home) home = fresh(made.empty() ? source.name : source.name + " cut " + std::to_string(made.size()));
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = source.index[t * 3 + k];
                const auto [found, first] = moved[home].try_emplace(v, static_cast<uint32_t>(home->position.size()));
                if (first) home->position.push_back(source.position[v]), home->normal.push_back(source.normal[v]), home->uv.push_back(source.uv[v]);
                home->index.push_back(found->second);
            }
        }
        out.meshes[m] = std::move(made[0].second);
        for (size_t i = 1; i < made.size(); ++i) out.meshes.push_back(std::move(made[i].second));
    }
    for (const Mesh& m : out.meshes) sum.after += static_cast<int>(m.index.size() / 3);
    if (count) *count = sum;
    return out;
}

}  // namespace se::bake
