#include "engine/renderer/ClusterMesh.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <numeric>
#include <unordered_map>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "meshoptimizer.h"
#include "metis.h"

namespace se {

namespace {

// Raise when what BuildUncached makes changes for the same input. The meshoptimizer version is in
// the key on its own.
constexpr uint32_t kCacheVersion = 3;
constexpr uint32_t kLightUvVersion = 2;
constexpr float kSameLightUv = 1.0f / 65536.0f;
constexpr int      kMeshopt      = MESHOPTIMIZER_VERSION;

constexpr uint32_t kClusterMin = 124, kClusterMax = ClusterMesh::kMaxTriangles;
constexpr uint32_t kGroupMin = 8, kGroupMax = 32;
constexpr uint32_t kMaxLevels = 40;
// What cutting a link costs a partition: two triangles that share an edge, and the weak links that
// keep a small separate piece with what is near it.
constexpr idx_t kSharedEdgeCost = 4 * 65;
constexpr idx_t kNearCost       = 1;
constexpr int   kNearWindow     = 16;  // elements looked at on either side in Morton order
constexpr int   kNearLinks      = 5;   // links an element of a small piece gets at most

// --- the mesh ------------------------------------------------------------------------------------

struct Mesh {
    const ClusterMeshInput& in;
    std::vector<uint32_t>   place;     // vertices in the same position share a place
    std::vector<uint32_t>   material;  // a vertex's, from the first triangle that uses it
    std::vector<uint32_t>   wedge;     // the vertex that stands for it when simplifying (itself, or a copy of it in all but rounding)

    explicit Mesh(const ClusterMeshInput& input) : in(input) {
        SE_LOAD_SCOPE("ClusterMesh: weld");
        struct Key {
            uint32_t x, y, z;
            bool     operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; }
        };
        struct KeyHash {
            size_t operator()(const Key& k) const { return static_cast<size_t>(Hash64(&k, sizeof k)); }
        };
        std::unordered_map<Key, uint32_t, KeyHash> ids;
        ids.reserve(in.VertexCount);
        place.resize(in.VertexCount);
        for (size_t v = 0; v < in.VertexCount; ++v) {
            const glm::vec3 p = Pos(static_cast<uint32_t>(v));
            uint32_t        b[3];
            for (int a = 0; a < 3; ++a) {
                const float f = p[a] == 0.0f ? 0.0f : p[a];  // -0 and 0 are one place
                std::memcpy(&b[a], &f, sizeof f);
            }
            place[v] = ids.emplace(Key{b[0], b[1], b[2]}, static_cast<uint32_t>(ids.size())).first->second;
        }
        material.assign(in.VertexCount, ~0u);
        for (size_t t = 0; t < in.IndexCount / 3; ++t)
            for (int k = 0; k < 3; ++k) {
                uint32_t& m = material[in.Indices[3 * t + k]];
                if (m == ~0u) m = in.Materials ? in.Materials[t] : 0u;
            }
        // Copies of a vertex that differ by less than can be seen (texture coordinates within
        // 1/1024, normals within a degree: what an exporter leaves when it rounds) are one for
        // the simplifier, which can only collapse along a seam, not across it: a scanned rock had
        // such a "seam" at two places in three and could not be simplified at all.
        wedge.resize(in.VertexCount);
        std::vector<uint32_t> byPlace(in.VertexCount);
        std::iota(byPlace.begin(), byPlace.end(), 0u);
        std::sort(byPlace.begin(), byPlace.end(), [&](uint32_t a, uint32_t b) { return place[a] != place[b] ? place[a] < place[b] : a < b; });
        constexpr float kSameUv = 1.0f / 1024.0f, kSameNormal = 0.99985f;  // cos 1 degree
        for (size_t i = 0; i < byPlace.size();) {
            size_t j = i;
            while (j < byPlace.size() && place[byPlace[j]] == place[byPlace[i]]) ++j;
            for (size_t a = i; a < j; ++a) {
                const uint32_t v = byPlace[a];
                wedge[v]         = v;
                for (size_t b = i; b < a; ++b) {
                    const uint32_t r = byPlace[b];
                    if (wedge[r] != r || material[r] != material[v]) continue;
                    if (in.UVs && (std::fabs(UV(r)[0] - UV(v)[0]) > kSameUv || std::fabs(UV(r)[1] - UV(v)[1]) > kSameUv)) continue;
                    if (in.LightUVs && (std::fabs(LightUV(r)[0] - LightUV(v)[0]) > kSameLightUv || std::fabs(LightUV(r)[1] - LightUV(v)[1]) > kSameLightUv)) continue;
                    if (in.Normals) {
                        const float* nr = Normal(r);
                        const float* nv = Normal(v);
                        if (nr[0] * nv[0] + nr[1] * nv[1] + nr[2] * nv[2] < kSameNormal) continue;
                    }
                    wedge[v] = r;
                    break;
                }
            }
            i = j;
        }
    }
    glm::vec3 Pos(uint32_t v) const {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(in.Positions) + v * in.PositionStride);
        return {p[0], p[1], p[2]};
    }
    const float* Normal(uint32_t v) const {
        return reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(in.Normals) + v * in.NormalStride);
    }
    const float* UV(uint32_t v) const { return reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(in.UVs) + v * in.UVStride); }
    const float* LightUV(uint32_t v) const { return reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(in.LightUVs) + v * in.LightUVStride); }
};

uint64_t EdgeKey(uint32_t a, uint32_t b) { return a < b ? (uint64_t(a) << 32) | b : (uint64_t(b) << 32) | a; }

// --- spheres -------------------------------------------------------------------------------------

glm::vec4 SphereAround(const Mesh& mesh, const uint32_t* indices, size_t count) {
    glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
    for (size_t i = 0; i < count; ++i) {
        const glm::vec3 p = mesh.Pos(indices[i]);
        lo = glm::min(lo, p), hi = glm::max(hi, p);
    }
    const glm::vec3 c = 0.5f * (lo + hi);
    float           r = 0.0f;
    for (size_t i = 0; i < count; ++i) r = std::max(r, glm::length(mesh.Pos(indices[i]) - c));
    return {c, r};
}

// A sphere that holds all of `spheres`.
template <class Get>
glm::vec4 SphereOfSpheres(size_t count, Get get) {
    glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
    for (size_t i = 0; i < count; ++i) {
        const glm::vec4 s = get(i);
        lo = glm::min(lo, glm::vec3(s) - s.w), hi = glm::max(hi, glm::vec3(s) + s.w);
    }
    const glm::vec3 c = 0.5f * (lo + hi);
    float           r = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const glm::vec4 s = get(i);
        r = std::max(r, glm::length(glm::vec3(s) - c) + s.w);
    }
    return {c, r};
}

// --- partitioning --------------------------------------------------------------------------------

// The order of points along a Morton curve through their box: points near in it are near in space.
std::vector<uint32_t> MortonOrder(const std::vector<glm::vec3>& points) {
    auto spread = [](uint32_t x) {  // 10 bits to every third of 30
        x &= 1023u;
        x = (x | (x << 16)) & 0x030000FFu;
        x = (x | (x << 8)) & 0x0300F00Fu;
        x = (x | (x << 4)) & 0x030C30C3u;
        x = (x | (x << 2)) & 0x09249249u;
        return x;
    };
    glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
    for (const glm::vec3& p : points) lo = glm::min(lo, p), hi = glm::max(hi, p);
    const glm::vec3       size = glm::max(hi - lo, glm::vec3(1e-20f));
    std::vector<uint32_t> code(points.size()), order(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const glm::vec3 q = (points[i] - lo) / size * 1023.0f;
        code[i] = spread(uint32_t(q.x)) | (spread(uint32_t(q.y)) << 1) | (spread(uint32_t(q.z)) << 2);
    }
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return code[a] != code[b] ? code[a] < code[b] : a < b; });
    return order;
}

// A graph as METIS takes it: node i's links are Adjacency[Offsets[i] .. Offsets[i + 1]).
struct Graph {
    std::vector<idx_t> Offsets{0}, Adjacency, Cost;
};

// Links between nodes, both ways, before they are made a graph; the same pair twice adds up.
struct Links {
    struct Link {
        uint32_t a, b;
        idx_t    cost;
    };
    std::vector<Link> list;
    void Add(uint32_t a, uint32_t b, idx_t cost) {
        if (a == b) return;
        list.push_back({a, b, cost});
        list.push_back({b, a, cost});
    }
    Graph Make(uint32_t nodes) {
        std::sort(list.begin(), list.end(), [](const Link& x, const Link& y) { return x.a != y.a ? x.a < y.a : x.b < y.b; });
        Graph g;
        g.Offsets.assign(nodes + 1, 0);
        for (size_t i = 0; i < list.size();) {
            size_t j    = i;
            idx_t  cost = 0;
            while (j < list.size() && list[j].a == list[i].a && list[j].b == list[i].b) cost += list[j++].cost;
            g.Adjacency.push_back(static_cast<idx_t>(list[i].b));
            g.Cost.push_back(cost);
            ++g.Offsets[list[i].a + 1];
            i = j;
        }
        for (uint32_t i = 0; i < nodes; ++i) g.Offsets[i + 1] += g.Offsets[i];
        return g;
    }
};

struct DisjointSet {
    std::vector<uint32_t> up;
    explicit DisjointSet(size_t n) : up(n) { std::iota(up.begin(), up.end(), 0u); }
    uint32_t Find(uint32_t x) {
        while (up[x] != x) x = up[x] = up[up[x]];
        return x;
    }
    void Join(uint32_t a, uint32_t b) {
        a = Find(a), b = Find(b);
        if (a != b) up[std::max(a, b)] = std::min(a, b);
    }
};

// Weak links from each element of a small piece (one that shares nothing with the rest) to the
// nearest few elements of other pieces, among its neighbours in Morton order. Without them a piece
// that touches nothing goes into whatever part is left over, wherever that is. `centers` are in
// node order (which is Morton order); `kind` (may be null): only elements of the same kind link.
void AddNearLinks(Links& links, const std::vector<glm::vec3>& centers, DisjointSet& pieces, uint32_t smallPiece, const std::vector<uint32_t>* kind) {
    const uint32_t        n = static_cast<uint32_t>(centers.size());
    std::vector<uint32_t> size(n, 0);
    for (uint32_t i = 0; i < n; ++i) ++size[pieces.Find(i)];
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t own = pieces.Find(i);
        if (size[own] >= smallPiece) continue;
        std::pair<float, uint32_t> best[kNearLinks];
        int                        found = 0;
        const uint32_t             from  = i > uint32_t(kNearWindow) ? i - kNearWindow : 0u;
        const uint32_t             to    = std::min(n, i + kNearWindow + 1);
        for (uint32_t j = from; j < to; ++j) {
            if (j == i || pieces.Find(j) == own || (kind && (*kind)[j] != (*kind)[i])) continue;
            const glm::vec3 d  = centers[j] - centers[i];
            const float     d2 = glm::dot(d, d);
            if (found < kNearLinks) best[found++] = {d2, j};
            else {
                auto worst = std::max_element(best, best + found);
                if (d2 < worst->first) *worst = {d2, j};
            }
        }
        for (int k = 0; k < found; ++k) links.Add(i, best[k].second, kNearCost);
    }
}

// Cuts nodes 0..n-1 into parts of at most maxSize, each aimed at (minSize + maxSize) / 2, cutting
// the cheapest links: METIS halves the graph, each half aimed at a whole number of parts, and the
// halves again until each fits. The balance is loose while many parts remain.
std::vector<std::vector<uint32_t>> Partition(Graph graph, uint32_t minSize, uint32_t maxSize) {
    struct Work {
        std::vector<uint32_t> nodes;
        Graph                 graph;
    };
    std::vector<std::vector<uint32_t>> parts;
    std::vector<Work>                  work(1);
    work[0].nodes.resize(graph.Offsets.size() - 1);
    std::iota(work[0].nodes.begin(), work[0].nodes.end(), 0u);
    work[0].graph = std::move(graph);
    while (!work.empty()) {
        Work w = std::move(work.back());
        work.pop_back();
        const uint32_t n = static_cast<uint32_t>(w.nodes.size());
        if (n == 0) continue;
        if (n <= maxSize) {
            parts.push_back(std::move(w.nodes));
            continue;
        }
        const uint32_t target = (minSize + maxSize) / 2;
        const uint32_t wanted = std::max<uint32_t>(2, (n + target / 2) / target);
        const float    left   = float(wanted / 2) / float(wanted);
        std::vector<idx_t> side(n, 0);
        bool               split = false;
        if (!w.graph.Adjacency.empty()) {
            idx_t options[METIS_NOPTIONS];
            METIS_SetDefaultOptions(options);
            options[METIS_OPTION_UFACTOR] = (wanted >= 128 || maxSize / minSize > 1) ? 200 : 1;
            idx_t  nodes = static_cast<idx_t>(n), constraints = 1, halves = 2, cut = 0;
            real_t weights[2] = {left, 1.0f - left};
            if (METIS_PartGraphRecursive(&nodes, &constraints, w.graph.Offsets.data(), w.graph.Adjacency.data(), nullptr, nullptr, w.graph.Cost.data(),
                                         &halves, weights, nullptr, options, &cut, side.data()) == METIS_OK) {
                const size_t first = static_cast<size_t>(std::count(side.begin(), side.end(), 0));
                split              = first > 0 && first < n;
            }
        }
        if (!split) {  // no links, or all on one side: cut in node order (Morton order, so still near)
            const uint32_t k = std::clamp<uint32_t>(uint32_t(std::lround(n * left)), 1u, n - 1);
            for (uint32_t i = 0; i < n; ++i) side[i] = i < k ? 0 : 1;
        }
        Work               half[2];
        std::vector<idx_t> local(n);
        for (uint32_t i = 0; i < n; ++i) {
            local[i] = static_cast<idx_t>(half[side[i]].nodes.size());
            half[side[i]].nodes.push_back(w.nodes[i]);
        }
        for (uint32_t i = 0; i < n; ++i) {
            Graph& g = half[side[i]].graph;
            for (idx_t e = w.graph.Offsets[i]; e < w.graph.Offsets[i + 1]; ++e) {
                const idx_t j = w.graph.Adjacency[e];
                if (side[j] != side[i]) continue;
                g.Adjacency.push_back(local[j]);
                g.Cost.push_back(w.graph.Cost[e]);
            }
            g.Offsets.push_back(static_cast<idx_t>(g.Adjacency.size()));
        }
        work.push_back(std::move(half[1]));
        work.push_back(std::move(half[0]));
    }
    return parts;
}

// Pairs of elements that share an edge (by place), each pair once per shared edge. `edges`:
// (edge key, element), any order.
template <class OnPair>
void SharedEdges(std::vector<std::pair<uint64_t, uint32_t>>& edges, OnPair onPair) {
    std::sort(edges.begin(), edges.end());
    for (size_t i = 0; i < edges.size();) {
        size_t j = i;
        while (j < edges.size() && edges[j].first == edges[i].first) ++j;
        if (j - i <= 8) {
            for (size_t a = i; a < j; ++a)
                for (size_t b = a + 1; b < j; ++b)
                    if (edges[a].second != edges[b].second) onPair(edges[a].second, edges[b].second);
        } else {  // an edge many triangles share: a chain is enough to keep them together
            for (size_t a = i + 1; a < j; ++a)
                if (edges[a].second != edges[a - 1].second) onPair(edges[a - 1].second, edges[a].second);
        }
        i = j;
    }
}

// Cuts triangles into parts of 124 to 128 (fewer when there are fewer), triangles that share an
// edge kept together where they can be. `tris`: three vertex ids a triangle. Returns, a part each,
// the triangles' numbers.
std::vector<std::vector<uint32_t>> PartitionTriangles(const Mesh& mesh, const uint32_t* tris, uint32_t count) {
    if (count <= kClusterMax) {
        std::vector<std::vector<uint32_t>> one(1, std::vector<uint32_t>(count));
        std::iota(one[0].begin(), one[0].end(), 0u);
        return one;
    }
    std::vector<glm::vec3> centers(count);
    for (uint32_t t = 0; t < count; ++t)
        centers[t] = (mesh.Pos(tris[3 * t]) + mesh.Pos(tris[3 * t + 1]) + mesh.Pos(tris[3 * t + 2])) / 3.0f;
    const std::vector<uint32_t> order = MortonOrder(centers);  // node k is triangle order[k]
    std::vector<uint32_t>       rank(count);
    std::vector<glm::vec3>      nodeCenters(count);
    for (uint32_t k = 0; k < count; ++k) rank[order[k]] = k, nodeCenters[k] = centers[order[k]];

    std::vector<std::pair<uint64_t, uint32_t>> edges;
    edges.reserve(3 * size_t(count));
    for (uint32_t t = 0; t < count; ++t)
        for (int e = 0; e < 3; ++e) {
            const uint32_t a = mesh.place[tris[3 * t + e]], b = mesh.place[tris[3 * t + (e + 1) % 3]];
            if (a != b) edges.push_back({EdgeKey(a, b), rank[t]});
        }
    Links       links;
    DisjointSet pieces(count);
    SharedEdges(edges, [&](uint32_t a, uint32_t b) {
        links.Add(a, b, kSharedEdgeCost);
        pieces.Join(a, b);
    });
    AddNearLinks(links, nodeCenters, pieces, kClusterMax, nullptr);
    std::vector<std::vector<uint32_t>> parts = Partition(links.Make(count), kClusterMin, kClusterMax);
    for (auto& part : parts)
        for (uint32_t& k : part) k = order[k];
    return parts;
}

// --- building ------------------------------------------------------------------------------------

struct Builder {
    const Mesh&           mesh;
    ClusterMesh&          out;
    std::vector<uint32_t> generatedBy;  // a cluster's: the group it was made from (~0: the original's)

    // A new cluster of `tris` (three vertex ids each) of one material.
    uint32_t AddCluster(const uint32_t* tris, uint32_t count, uint32_t material, uint32_t level) {
        ClusterMeshCluster c;
        c.FirstIndex    = static_cast<uint32_t>(out.Indices.size());
        c.TriangleCount = count;
        c.Material      = material;
        c.Level         = level;
        out.Indices.insert(out.Indices.end(), tris, tris + 3 * size_t(count));
        c.Bounds    = SphereAround(mesh, tris, 3 * size_t(count));
        c.LodBounds = c.Bounds;
        out.Clusters.push_back(c);
        generatedBy.push_back(~0u);
        return static_cast<uint32_t>(out.Clusters.size() - 1);
    }

    // Clusters of `tris` (three vertex ids each), split by material and then into parts of 124
    // to 128 triangles. Returns how many.
    uint32_t AddClusters(const std::vector<uint32_t>& tris, uint32_t level, std::vector<uint32_t>* made) {
        std::unordered_map<uint32_t, std::vector<uint32_t>> byMaterial;
        for (size_t t = 0; t < tris.size() / 3; ++t) {
            std::vector<uint32_t>& list = byMaterial[mesh.material[tris[3 * t]]];
            list.insert(list.end(), tris.begin() + 3 * t, tris.begin() + 3 * t + 3);
        }
        std::vector<uint32_t> materials;
        for (auto& [m, list] : byMaterial) materials.push_back(m);
        std::sort(materials.begin(), materials.end());
        uint32_t              n = 0;
        std::vector<uint32_t> part;
        for (uint32_t m : materials) {
            const std::vector<uint32_t>& list = byMaterial[m];
            for (const std::vector<uint32_t>& p : PartitionTriangles(mesh, list.data(), static_cast<uint32_t>(list.size() / 3))) {
                part.clear();
                for (uint32_t t : p) part.insert(part.end(), list.begin() + 3 * t, list.begin() + 3 * t + 3);
                const uint32_t c = AddCluster(part.data(), static_cast<uint32_t>(p.size()), m, level);
                if (made) made->push_back(c);
                ++n;
            }
        }
        return n;
    }

    // The clusters' edges, by place: (edge key, the cluster's number in `level`).
    std::vector<std::pair<uint64_t, uint32_t>> LevelEdges(const std::vector<uint32_t>& level) const {
        std::vector<std::pair<uint64_t, uint32_t>> edges;
        for (uint32_t i = 0; i < level.size(); ++i) {
            const ClusterMeshCluster& c = out.Clusters[level[i]];
            for (uint32_t t = 0; t < c.TriangleCount; ++t)
                for (int e = 0; e < 3; ++e) {
                    const uint32_t a = mesh.place[out.Indices[c.FirstIndex + 3 * t + e]];
                    const uint32_t b = mesh.place[out.Indices[c.FirstIndex + 3 * t + (e + 1) % 3]];
                    if (a != b) edges.push_back({EdgeKey(a, b), i});
                }
        }
        return edges;
    }

    // The level's clusters in groups of 8 to 32 that share many edges (all in one when 32 or fewer).
    // Two clusters made from the same group cost less to part, so the border of a group is seldom
    // the border of the group above it (a border held at every level would never be simplified).
    std::vector<std::vector<uint32_t>> Groups(const std::vector<uint32_t>& level, std::vector<std::pair<uint64_t, uint32_t>> edges) const {
        const uint32_t n = static_cast<uint32_t>(level.size());
        if (n <= kGroupMax) {
            std::vector<std::vector<uint32_t>> one(1, std::vector<uint32_t>(n));
            std::iota(one[0].begin(), one[0].end(), 0u);
            return one;
        }
        std::vector<glm::vec3> centers(n);
        for (uint32_t i = 0; i < n; ++i) centers[i] = glm::vec3(out.Clusters[level[i]].Bounds);
        const std::vector<uint32_t> order = MortonOrder(centers);
        std::vector<uint32_t>       rank(n);
        std::vector<glm::vec3>      nodeCenters(n);
        for (uint32_t k = 0; k < n; ++k) rank[order[k]] = k, nodeCenters[k] = centers[order[k]];
        for (auto& e : edges) e.second = rank[e.second];

        std::vector<std::pair<uint32_t, uint32_t>> pairs;
        SharedEdges(edges, [&](uint32_t a, uint32_t b) { pairs.push_back({std::min(a, b), std::max(a, b)}); });
        std::sort(pairs.begin(), pairs.end());
        Links       links;
        DisjointSet pieces(n);
        for (size_t i = 0; i < pairs.size();) {
            size_t j = i;
            while (j < pairs.size() && pairs[j] == pairs[i]) ++j;
            const uint32_t a = pairs[i].first, b = pairs[i].second;
            const uint32_t ga = generatedBy[level[order[a]]], gb = generatedBy[level[order[b]]];
            const bool     siblings = ga != ~0u && ga == gb;
            links.Add(a, b, static_cast<idx_t>(j - i) * (siblings ? 12 : 16) + 4);
            pieces.Join(a, b);
            i = j;
        }
        AddNearLinks(links, nodeCenters, pieces, kGroupMax, nullptr);
        std::vector<std::vector<uint32_t>> groups = Partition(links.Make(n), kGroupMin, kGroupMax);
        for (auto& g : groups)
            for (uint32_t& k : g) k = order[k];
        return groups;
    }

    // A coplanar collapse can have zero position error yet put an interior point several
    // lightmap texels outside its chart. Keep vertices where the incident triangles do
    // not agree on a single affine map. Uniformly mapped faces can still simplify.
    void KeepLightMapping(const std::vector<uint32_t>& global, const std::vector<uint32_t>& local,
                          const std::vector<glm::vec3>& positions, std::vector<uint8_t>& lock) const {
        const auto uv = [&](uint32_t i) {
            const float* p = mesh.LightUV(global[i]);
            return glm::dvec2(p[0], p[1]);
        };
        std::vector<uint32_t> first(global.size(), UINT32_MAX);
        for (uint32_t t = 0; t < local.size(); t += 3) {
            for (int k = 0; k < 3; ++k) {
                const uint32_t i = local[t + k];
                if (lock[i]) continue;
                if (first[i] == UINT32_MAX) {
                    first[i] = t;
                    continue;
                }
                const auto f = first[i];
                const uint32_t a = local[f], b = local[f + 1], c = local[f + 2];
                const glm::dvec3 p = positions[a], x = glm::dvec3(positions[b]) - p, y = glm::dvec3(positions[c]) - p;
                const glm::dvec3 n = glm::cross(x, y);
                const double area2 = glm::dot(n, n);
                if (!(area2 > 0.0)) {
                    lock[i] = 1;
                    continue;
                }
                for (int j = 0; j < 3; ++j) {
                    const uint32_t v = local[t + j];
                    if (v == a || v == b || v == c) continue;
                    const glm::dvec3 d = glm::dvec3(positions[v]) - p;
                    const double u = glm::dot(glm::cross(d, y), n) / area2, w = glm::dot(glm::cross(x, d), n) / area2;
                    const glm::dvec2 error = uv(a) + u * (uv(b) - uv(a)) + w * (uv(c) - uv(a)) - uv(v);
                    if (std::max(std::abs(error.x), std::abs(error.y)) > kSameLightUv) {
                        lock[i] = 1;
                        break;
                    }
                }
            }
        }
    }

    // Simplifies group `gi` (its clusters `children`, numbers into the level) to about half its
    // triangles, the places in `locked` held still, and cuts the result into the new level's clusters.
    void Reduce(uint32_t gi, const std::vector<uint32_t>& children, const std::vector<uint32_t>& locked, uint32_t level, std::vector<uint32_t>& next) {
        ClusterMeshGroup& group = out.Groups[gi];
        // The merged children, over their own vertices (numbered from 0).
        std::vector<uint32_t>                 global, local;
        std::unordered_map<uint32_t, uint32_t> localOf;
        std::unordered_map<uint32_t, uint32_t> trisOfMaterial;
        for (uint32_t c : children) {
            const ClusterMeshCluster& cl = out.Clusters[c];
            trisOfMaterial[cl.Material] += cl.TriangleCount;
            for (uint32_t i = 0; i < 3 * cl.TriangleCount; ++i) {
                const uint32_t v = mesh.wedge[out.Indices[cl.FirstIndex + i]];
                auto [it, added] = localOf.emplace(v, static_cast<uint32_t>(global.size()));
                if (added) global.push_back(v);
                local.push_back(it->second);
            }
        }
        const size_t           vertices = global.size(), triangles = local.size() / 3;
        std::vector<glm::vec3> positions(vertices);
        std::vector<uint8_t>   lock(vertices, 0);
        glm::vec3              lo(FLT_MAX), hi(-FLT_MAX);
        for (size_t i = 0; i < vertices; ++i) {
            positions[i] = mesh.Pos(global[i]);
            lo = glm::min(lo, positions[i]), hi = glm::max(hi, positions[i]);
            lock[i] = std::binary_search(locked.begin(), locked.end(), mesh.place[global[i]]) ? 1 : 0;
        }
        if (mesh.in.LightUVs) KeepLightMapping(global, local, positions, lock);
        // What else a vertex carries, weighed as Unreal's builder weighs it against positions
        // scaled to a mean triangle of 0.25: normals 1, texture coordinates 1 / (128 x the mean
        // triangle's size in them). meshoptimizer scales positions to a box of 1 instead, so the
        // weights are scaled by the same factor (and its error, in the mesh's units, comes out the same).
        float area = 0.0f, uvArea = 0.0f, lightArea = 0.0f;
        const auto areaIn = [](const float* a, const float* b, const float* c) { return 0.5f * std::fabs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])); };
        for (size_t t = 0; t < triangles; ++t) {
            const glm::vec3 a = positions[local[3 * t]], b = positions[local[3 * t + 1]], c = positions[local[3 * t + 2]];
            area += 0.5f * glm::length(glm::cross(b - a, c - a));
            const uint32_t va = global[local[3 * t]], vb = global[local[3 * t + 1]], vc = global[local[3 * t + 2]];
            if (mesh.in.UVs) uvArea += areaIn(mesh.UV(va), mesh.UV(vb), mesh.UV(vc));
            if (mesh.in.LightUVs) lightArea += areaIn(mesh.LightUV(va), mesh.LightUV(vb), mesh.LightUV(vc));
        }
        const glm::vec3 box     = hi - lo;
        const float     extent  = std::max(std::max(box.x, box.y), std::max(box.z, 1e-20f));
        const float     triSize = std::sqrt(area / float(std::max<size_t>(triangles, 1)));
        const float     toUnit  = 4.0f * std::max(triSize, 1e-20f) / extent;  // (1 / extent) / (0.25 / triSize)
        std::vector<float> attributes, weights;
        size_t             perVertex = 0;
        if (mesh.in.Normals) {
            perVertex += 3;
            for (int k = 0; k < 3; ++k) weights.push_back(1.0f * toUnit);
        }
        if (mesh.in.UVs) {
            perVertex += 2;
            const float uvTri = std::max(std::sqrt(uvArea / float(std::max<size_t>(triangles, 1))), 1.0f / 1024.0f);
            for (int k = 0; k < 2; ++k) weights.push_back(toUnit / (128.0f * uvTri));
        }
        // (A place in the light's map is a place on the surface: weighed by how far on it the point it
        // names has moved, like the position itself.)
        if (mesh.in.LightUVs) {
            perVertex += 2;
            const float lightTri = std::max(std::sqrt(lightArea / float(std::max<size_t>(triangles, 1))), 1e-7f);
            for (int k = 0; k < 2; ++k) weights.push_back(0.25f * toUnit / lightTri);
        }
        attributes.reserve(vertices * perVertex);
        for (size_t i = 0; i < vertices; ++i) {
            if (mesh.in.Normals) attributes.insert(attributes.end(), mesh.Normal(global[i]), mesh.Normal(global[i]) + 3);
            if (mesh.in.UVs) attributes.insert(attributes.end(), mesh.UV(global[i]), mesh.UV(global[i]) + 2);
            if (mesh.in.LightUVs) attributes.insert(attributes.end(), mesh.LightUV(global[i]), mesh.LightUV(global[i]) + 2);
        }

        // Half the triangles, in as many clusters as that needs (per material, as clusters keep one).
        uint32_t parents = 0;
        for (auto& [m, count] : trisOfMaterial) parents += (count + 2 * kClusterMax - 1) / (2 * kClusterMax);
        uint32_t              perCluster = kClusterMax - 2;
        std::vector<uint32_t> simplified(local.size()), tris;
        float                 error = 0.0f;
        uint32_t              made  = 0;
        std::vector<uint32_t> newClusters;
        for (int attempt = 1;; ++attempt) {
            const size_t target = size_t(parents) * perCluster;
            size_t       count  = local.size();
            error               = 0.0f;
            if (target < triangles) {
                SE_LOAD_SCOPE("ClusterMesh: simplify");
                count = perVertex ? meshopt_simplifyWithAttributes(simplified.data(), local.data(), local.size(), &positions[0].x, vertices, sizeof(glm::vec3),
                                                                   attributes.data(), perVertex * sizeof(float), weights.data(), perVertex, lock.data(), 3 * target,
                                                                   FLT_MAX, meshopt_SimplifyErrorAbsolute, &error)
                                  : meshopt_simplifyWithAttributes(simplified.data(), local.data(), local.size(), &positions[0].x, vertices, sizeof(glm::vec3),
                                                                   nullptr, 0, nullptr, 0, lock.data(), 3 * target, FLT_MAX, meshopt_SimplifyErrorAbsolute, &error);
            } else {
                std::copy(local.begin(), local.end(), simplified.begin());
            }
            tris.resize(count);
            for (size_t i = 0; i < count; ++i) tris[i] = global[simplified[i]];
            // Undo the clusters of a try that made too many.
            out.Indices.resize(newClusters.empty() ? out.Indices.size() : out.Clusters[newClusters[0]].FirstIndex);
            if (!newClusters.empty()) {
                out.Clusters.resize(newClusters[0]);
                generatedBy.resize(newClusters[0]);
            }
            newClusters.clear();
            {
                SE_LOAD_SCOPE("ClusterMesh: recut a group");
                made = AddClusters(tris, level + 1, &newClusters);
            }
            if (made <= parents || perCluster - 2 <= kClusterMax / 2) break;
            // A group of many materials cuts into more clusters than its share (each material's
            // remainder is a cluster of its own) and may never come down to it: fewer clusters than
            // its children is enough after a second try.
            if (attempt >= 2 && made < children.size()) break;
            // Too many: simplify further, from the children again, aimed at the share at once (two
            // triangles less a cluster each try took up to 31 tries: 85% of the Bistro's build).
            const uint32_t cut = std::max<uint32_t>(2u, perCluster * (made - parents) / made);
            perCluster         = std::max<uint32_t>(kClusterMax / 2, perCluster - cut);
        }
        group.ParentError = std::max(group.ParentError, error);
        group.Parents     = made;
        for (uint32_t c : newClusters) {
            ClusterMeshCluster& cl = out.Clusters[c];
            cl.LodBounds           = group.LodBounds;
            cl.LodError            = group.ParentError;
            generatedBy[c]         = gi;
            next.push_back(c);
        }
    }

    void Run() {
        // Level 0: the original's triangles.
        std::vector<uint32_t> all(mesh.in.Indices, mesh.in.Indices + mesh.in.IndexCount - mesh.in.IndexCount % 3);
        std::vector<uint32_t> level;
        {
            SE_LOAD_SCOPE("ClusterMesh: level 0 clusters");
            AddClusters(all, 0, &level);
        }
        for (uint32_t depth = 0;; ++depth) {
            ClusterMeshLevel stats;
            for (uint32_t c : level) {
                stats.Clusters++;
                stats.Triangles += out.Clusters[c].TriangleCount;
                stats.MaxError = std::max(stats.MaxError, out.Clusters[c].LodError);
            }
            out.Levels.push_back(stats);
            if (level.size() < 2 || depth + 1 >= kMaxLevels || mesh.in.Whole) break;

            const size_t clustersBefore = out.Clusters.size(), indicesBefore = out.Indices.size(), groupsBefore = out.Groups.size();
            std::vector<std::pair<uint64_t, uint32_t>> edges = LevelEdges(level);
            std::vector<std::vector<uint32_t>>         groups;
            {
                SE_LOAD_SCOPE("ClusterMesh: groups");
                groups = Groups(level, edges);
            }
            // The places on edges between groups: held still when each is simplified.
            std::vector<uint32_t> groupOf(level.size());
            for (uint32_t g = 0; g < groups.size(); ++g)
                for (uint32_t i : groups[g]) groupOf[i] = g;
            std::vector<std::vector<uint32_t>> locked(groups.size());
            std::sort(edges.begin(), edges.end());
            for (size_t i = 0; i < edges.size();) {
                size_t j      = i;
                bool   border = false;
                while (j < edges.size() && edges[j].first == edges[i].first) border |= groupOf[edges[j++].second] != groupOf[edges[i].second];
                if (border)
                    for (size_t k = i; k < j; ++k) {
                        std::vector<uint32_t>& l = locked[groupOf[edges[k].second]];
                        l.push_back(uint32_t(edges[k].first >> 32));
                        l.push_back(uint32_t(edges[k].first));
                    }
                i = j;
            }
            std::vector<uint32_t> next;
            for (uint32_t g = 0; g < groups.size(); ++g) {
                std::sort(locked[g].begin(), locked[g].end());
                locked[g].erase(std::unique(locked[g].begin(), locked[g].end()), locked[g].end());
                std::vector<uint32_t> children;
                for (uint32_t i : groups[g]) children.push_back(level[i]);
                const uint32_t gi = static_cast<uint32_t>(out.Groups.size());
                ClusterMeshGroup group;
                group.Level     = depth;
                group.Children  = static_cast<uint32_t>(children.size());
                group.LodBounds = SphereOfSpheres(children.size(), [&](size_t i) { return out.Clusters[children[i]].LodBounds; });
                for (uint32_t c : children) {
                    group.ParentError     = std::max(group.ParentError, out.Clusters[c].LodError);
                    out.Clusters[c].Group = gi;
                }
                out.Groups.push_back(group);
                Reduce(gi, children, locked[g], depth, next);
                out.Levels.back().Groups++;
            }
            if (next.size() >= level.size()) {  // nothing more comes off: this level is the last, what was made of it goes
                out.Clusters.resize(clustersBefore);
                out.Indices.resize(indicesBefore);
                out.Groups.resize(groupsBefore);
                generatedBy.resize(clustersBefore);
                out.Levels.back().Groups = 0;
                break;
            }
            level = std::move(next);
        }
        // The root: the last level in a group of its own, never simplified, always looked into.
        const uint32_t   gi = static_cast<uint32_t>(out.Groups.size());
        ClusterMeshGroup root;
        root.Level       = static_cast<uint32_t>(out.Levels.size() - 1);
        root.Children    = static_cast<uint32_t>(level.size());
        root.ParentError = ClusterMesh::kRootError;
        root.LodBounds   = SphereOfSpheres(level.size(), [&](size_t i) { return out.Clusters[level[i]].LodBounds; });
        for (uint32_t c : level) out.Clusters[c].Group = gi;
        out.Groups.push_back(root);
        out.Levels.back().Groups++;
    }
};

void AddStrided(Hasher& h, const void* first, size_t count, size_t stride, size_t size) {
    if (!first || count == 0) return;
    h.Add(first, (count - 1) * stride + size);
}

}  // namespace

ClusterMesh ClusterMesh::BuildUncached(const ClusterMeshInput& input) {
    SE_LOAD_SCOPE("ClusterMesh::BuildUncached");
    ClusterMesh out;
    if (!input.Positions || !input.Indices || input.VertexCount < 3 || input.IndexCount < 3) return out;
    const Mesh mesh(input);
    Builder    builder{mesh, out, {}};
    builder.Run();
    return out;
}

ClusterMesh ClusterMesh::Build(const ClusterMeshInput& input) {
    SE_LOAD_SCOPE("ClusterMesh::Build");
    if (!input.Positions || !input.Indices || input.VertexCount < 3 || input.IndexCount < 3) return {};
    Hasher key;
    key.Pod(kMeshopt).Pod(input.VertexCount).Pod(input.IndexCount);
    AddStrided(key, input.Positions, input.VertexCount, input.PositionStride, 3 * sizeof(float));
    key.Add(input.Indices, input.IndexCount * sizeof(uint32_t));
    key.Pod(input.Normals != nullptr).Pod(input.UVs != nullptr).Pod(input.Materials != nullptr);
    AddStrided(key, input.Normals, input.VertexCount, input.NormalStride, 3 * sizeof(float));
    AddStrided(key, input.UVs, input.VertexCount, input.UVStride, 2 * sizeof(float));
    if (input.LightUVs) AddStrided(key.Pod(true).Pod(kLightUvVersion), input.LightUVs, input.VertexCount, input.LightUVStride, 2 * sizeof(float));
    if (input.Materials) key.Add(input.Materials, input.IndexCount / 3 * sizeof(uint32_t));
    if (input.Whole) key.Str("whole");
    if (CacheBlob blob = DiskCache::Open("clustermesh", kCacheVersion, key.Value())) {
        BlobReader  in(blob.Data(), blob.Size());
        ClusterMesh m;
        in.Vec(m.Indices), in.Vec(m.Clusters), in.Vec(m.Groups), in.Vec(m.Levels);
        if (in.AtEnd()) {
            DiskCache::Tally(blob.Data(), blob.Size());
            return m;
        }
    }
    ClusterMesh m = BuildUncached(input);
    BlobWriter  out;
    out.Vec(m.Indices), out.Vec(m.Clusters), out.Vec(m.Groups), out.Vec(m.Levels);
    DiskCache::Tally(out.bytes.data(), out.bytes.size());
    DiskCache::Write("clustermesh", kCacheVersion, key.Value(), out.bytes.data(), out.bytes.size());
    return m;
}

float ClusterMesh::EdgeDepth(const glm::vec3& center, float radius, float nearPlane) {
    const float z = -center.z;
    if (z + radius <= nearPlane) {  // wholly behind the near plane (ClusterMesh.h)
        const float d = std::sqrt(center.x * center.x + center.y * center.y + center.z * center.z);
        return std::max(d - radius, nearPlane);
    }
    const float x  = std::sqrt(center.x * center.x + center.y * center.y);
    const float d2 = std::max(x * x + z * z, 1e-30f);
    const float t2 = d2 - radius * radius;  // squared distance to where rays from the eye touch the sphere
    float       cosOuter  = 0.0f;           // of the ray furthest off the axis that still meets the sphere
    bool        nearSlice = t2 <= 0.0f;     // the eye is inside the sphere
    if (!nearSlice) {
        const float t = std::sqrt(t2);
        cosOuter      = (z * t - x * radius) / d2;  // cos(centre's angle + the sphere's half-angle)
        nearSlice     = t * cosOuter < nearPlane;   // that ray touches it nearer than the near plane
    }
    if (nearSlice) {  // then the furthest point off the axis is on the circle the near plane cuts
        const float h     = nearPlane - z;
        const float outer = x + std::sqrt(std::max(radius * radius - h * h, 0.0f));
        cosOuter          = nearPlane / std::sqrt(outer * outer + nearPlane * nearPlane);
    }
    return std::max(z - radius, nearPlane) * cosOuter;
}

float ClusterMesh::EyeDistance(const glm::vec3& center, float radius, float nearPlane) { return std::max(glm::length(center) - radius, nearPlane); }

float ClusterMesh::LodScale(float fovY, float viewportHeight, float pixels) {
    return 0.5f / std::tan(0.5f * fovY) * viewportHeight / std::max(pixels, 1e-6f);
}

bool ClusterMesh::Drawn(uint32_t c, const glm::mat4& modelView, float lodScale, float nearPlane) const {
    const ClusterMeshCluster& cl = Clusters[c];
    const ClusterMeshGroup&   g  = Groups[cl.Group];
    const float sx = glm::length(glm::vec3(modelView[0])), sy = glm::length(glm::vec3(modelView[1])), sz = glm::length(glm::vec3(modelView[2]));
    const float maxScale = std::max(sx, std::max(sy, sz)), minScale = std::min(sx, std::min(sy, sz));
    auto depth = [&](const glm::vec4& s) { return EdgeDepth(glm::vec3(modelView * glm::vec4(glm::vec3(s), 1.0f)), s.w * maxScale, nearPlane); };
    if (!(depth(g.LodBounds) <= lodScale * minScale * g.ParentError)) return false;  // what the group became is fine enough
    return depth(cl.LodBounds) > lodScale * minScale * cl.LodError;                 // its own error is under the pixel
}

std::vector<uint32_t> ClusterMesh::Cut(const glm::mat4& modelView, float lodScale, float nearPlane, uint32_t* triangles) const {
    std::vector<uint32_t> drawn;
    uint32_t              tris = 0;
    for (uint32_t c = 0; c < Clusters.size(); ++c)
        if (Drawn(c, modelView, lodScale, nearPlane)) {
            drawn.push_back(c);
            tris += Clusters[c].TriangleCount;
        }
    if (triangles) *triangles = tris;
    return drawn;
}

}  // namespace se
