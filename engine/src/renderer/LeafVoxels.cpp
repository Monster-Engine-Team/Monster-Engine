#include "engine/renderer/LeafVoxels.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

#include <gtc/packing.hpp>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

constexpr uint32_t kCacheVersion   = 3;
constexpr uint32_t kClusterMax     = ClusterMesh::kMaxTriangles;
constexpr size_t   kFirstClusters  = 16;    // clusters of leaves the finest voxels of a node stand for
constexpr size_t   kJoined         = 4;     // nodes that become one a level up: cells twice as large are about a quarter as many
constexpr float    kFewer          = 0.5f;  // of the leaves' triangles: at most so many voxels in the finest level
constexpr uint32_t kMaxLevels      = 16;
constexpr float    kSampleSide     = 0.5f;  // of a cell: a triangle has a sample for each square of this side
constexpr uint32_t kMostSamples    = 256;   // ... at most
constexpr size_t   kLeastPieces    = 1000;   // fewer separate pieces: no crown (a fir's: 11,000 to 31,000; its branches: 50 to 700)
constexpr float    kSmallPiece     = 0.05f;  // of the mesh's radius: what most of a crown's pieces are smaller than (a fir's: 0.02)

uint32_t Scatter(uint32_t x) {
    x *= 0x9e3779b9u;
    x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

// The bits of three 21-bit numbers in turn: neighbours in space are near in this order (Morton, 1966).
uint64_t Interleave(const glm::uvec3& c) {
    const auto spread = [](uint64_t v) {
        v = (v | v << 32) & 0x1F00000000FFFFull, v = (v | v << 16) & 0x1F0000FF0000FFull;
        v = (v | v << 8) & 0x100F00F00F00F00Full, v = (v | v << 4) & 0x10C30C30C30C30C3ull;
        return (v | v << 2) & 0x1249249249249249ull;
    };
    return spread(c.x) | spread(c.y) << 1 | spread(c.z) << 2;
}

struct Box {
    glm::vec3 lo{1e30f}, hi{-1e30f};
    void      Add(const glm::vec3& p) { lo = glm::min(lo, p), hi = glm::max(hi, p); }
    glm::vec3 Centre() const { return 0.5f * (lo + hi); }
};

// The separate pieces: triangles joined by a vertex, or by two in one place.
struct Pieces {
    std::vector<uint32_t> of;       // a triangle: its piece
    std::vector<float>    radius;   // a piece
    std::vector<uint8_t>  closed;   // ... 1: a solid, each edge between two triangles

    Pieces(const std::vector<glm::vec3>& at, const uint32_t* indices, size_t triangles) {
        const std::vector<uint32_t> place = Places(at);
        std::vector<uint32_t>       root(at.size());
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](uint32_t v) {
            while (root[v] != v) root[v] = root[root[v]], v = root[v];
            return v;
        };
        for (size_t c = 0; c < 3 * triangles; c += 3)
            for (size_t k = 1; k < 3; ++k) {
                const uint32_t a = find(place[indices[c]]), b = find(place[indices[c + k]]);
                root[std::max(a, b)] = std::min(a, b);
            }
        std::vector<uint32_t> number(at.size(), 0xFFFFFFFFu);
        std::vector<Box>      boxes;
        of.resize(triangles);
        for (size_t t = 0; t < triangles; ++t) {
            uint32_t& n = number[find(place[indices[3 * t]])];
            if (n == 0xFFFFFFFFu) n = static_cast<uint32_t>(boxes.size()), boxes.emplace_back();
            of[t] = n;
            for (size_t k = 0; k < 3; ++k) boxes[n].Add(at[indices[3 * t + k]]);
        }
        for (const Box& b : boxes) radius.push_back(0.5f * glm::length(b.hi - b.lo));
        FindClosed(place, indices, triangles);
    }

   private:
    // Each vertex's first in the same place.
    static std::vector<uint32_t> Places(const std::vector<glm::vec3>& at) {
        std::vector<uint32_t> order(at.size()), first(at.size());
        std::iota(order.begin(), order.end(), 0u);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            const glm::vec3 &p = at[a], &q = at[b];
            return p.x != q.x ? p.x < q.x : p.y != q.y ? p.y < q.y : p.z != q.z ? p.z < q.z : a < b;
        });
        for (size_t i = 0; i < order.size(); ++i) first[order[i]] = i > 0 && at[order[i]] == at[order[i - 1]] ? first[order[i - 1]] : order[i];
        return first;
    }

    void FindClosed(const std::vector<uint32_t>& place, const uint32_t* indices, size_t triangles) {
        struct Edge {
            uint64_t ends;
            uint32_t piece;
        };
        std::vector<Edge> edges;
        edges.reserve(3 * triangles);
        for (size_t t = 0; t < triangles; ++t)
            for (size_t k = 0; k < 3; ++k) {
                const uint64_t a = place[indices[3 * t + k]], b = place[indices[3 * t + (k + 1) % 3]];
                if (a != b) edges.push_back({std::min(a, b) << 32 | std::max(a, b), of[t]});
            }
        std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.ends < b.ends; });
        closed.assign(radius.size(), 1);
        for (size_t i = 0; i < edges.size();) {
            size_t to = i + 1;
            while (to < edges.size() && edges[to].ends == edges[i].ends) ++to;
            if (to == i + 1) closed[edges[i].piece] = 0;
            i = to;
        }
    }
};

// The axes of a symmetric matrix (xx, yy, zz, xy, xz, yz), by Jacobi's rotations.
glm::mat3 Axes(const float (&s)[6]) {
    float     a[3][3] = {{s[0], s[3], s[4]}, {s[3], s[1], s[5]}, {s[4], s[5], s[2]}};
    glm::mat3 axes(1.0f);
    for (int turn = 0; turn < 12; ++turn) {
        const int p = turn % 3 == 2 ? 1 : 0, q = turn % 3 == 0 ? 1 : 2;
        if (std::abs(a[p][q]) < 1e-12f) continue;
        const float theta = 0.5f * (a[q][q] - a[p][p]) / a[p][q];
        const float t = (theta < 0.0f ? -1.0f : 1.0f) / (std::abs(theta) + std::sqrt(theta * theta + 1.0f)), c = 1.0f / std::sqrt(t * t + 1.0f), n = t * c;
        for (int k = 0; k < 3; ++k) {
            const float x = a[k][p], y = a[k][q];
            a[k][p] = c * x - n * y, a[k][q] = n * x + c * y;
        }
        for (int k = 0; k < 3; ++k) {
            const float x = a[p][k], y = a[q][k];
            a[p][k] = c * x - n * y, a[q][k] = n * x + c * y;
        }
        const glm::vec3 u = axes[p], v = axes[q];
        axes[p] = c * u - n * v, axes[q] = n * u + c * v;
    }
    return axes;
}

struct Sample {
    uint64_t  cell;
    glm::vec3 at, normal;
    float     area;      // of the leaf it stands for, as one side covers it
    uint32_t  triangle;
    glm::vec2 inside;    // its place in the triangle
};

struct Builder {
    const std::vector<ModelVertex>& vertices;
    const std::vector<uint32_t>&    indices;
    LeafVoxelMesh&                  out;

    std::vector<uint32_t> order;    // the triangles, neighbours together
    std::vector<uint32_t> piece;    // a triangle's
    std::vector<float>    shows;    // ... how much of it covers anything: half of a solid's (its far side covers nothing
                                    // more), less where the cells of the level below hide some of what is in them
    glm::vec3             corner{0.0f};
    glm::vec4             whole{0.0f};
    float                 side = 0.0f;  // of the finest cells

    std::vector<glm::vec2> kept;  // Coarsen's: of a triangle's area, what its cells show and all of it

    struct Node {
        size_t                from = 0, to = 0;  // its triangles, in `order`
        glm::vec4             sphere{0.0f};
        std::vector<uint32_t> clusters;  // what is drawn of it at this level
    };

    glm::vec3 At(uint32_t t, int k) const { return vertices[indices[3 * static_cast<size_t>(t) + static_cast<size_t>(k)]].Position; }

    void SampleTriangle(uint32_t t, float cell, std::vector<Sample>& to) const {
        const glm::vec3 a = At(t, 0), ab = At(t, 1) - a, ac = At(t, 2) - a, across = glm::cross(ab, ac);
        const float     twice = glm::length(across);
        if (twice <= 0.0f) return;
        const float    each  = kSampleSide * cell;
        const uint32_t count = std::clamp(static_cast<uint32_t>(std::ceil(0.5f * twice / (each * each))), 1u, kMostSamples);
        for (uint32_t i = 0; i < count; ++i) {
            // (The points of the plastic number's sequence, folded into the triangle: Roberts, 2018. One alone: its middle.)
            glm::vec2 in(1.0f / 3.0f);
            if (count > 1) {
                const float k = static_cast<float>(i) + 0.5f;
                in            = glm::fract(glm::vec2(0.5f) + k * glm::vec2(0.7548776662f, 0.5698402910f));
                if (in.x + in.y > 1.0f) in = 1.0f - in;
            }
            Sample s;
            s.at       = a + in.x * ab + in.y * ac;
            s.normal   = across / twice;
            s.area     = 0.5f * twice / static_cast<float>(count) * shows[t];
            s.triangle = t, s.inside = in;
            s.cell     = Interleave(glm::uvec3(glm::max((s.at - corner) / cell, glm::vec3(0.0f))));
            to.push_back(s);
        }
    }

    std::vector<Sample> Samples(size_t from, size_t to, float cell) const {
        std::vector<Sample> samples;
        for (size_t i = from; i < to; ++i) SampleTriangle(order[i], cell, samples);
        std::stable_sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.cell < b.cell; });
        return samples;
    }

    size_t CellsAt(float cell) const {
        const std::vector<Sample> samples = Samples(0, order.size(), cell);
        size_t                    cells = 0;
        for (size_t i = 0; i < samples.size(); ++i) cells += i == 0 || samples[i].cell != samples[i - 1].cell;
        return cells;
    }

    // One of the samples, each as likely as the leaf it stands for is large: its normal and colour are right on average
    // over many voxels (Cook, Halstead, Planck, Ryu: Stochastic Simplification of Aggregate Detail, 2007).
    static const Sample& Pick(const Sample* s, size_t n, float area) {
        float left = area * static_cast<float>(Scatter(static_cast<uint32_t>(s->cell ^ s->cell >> 32) + s->triangle)) / 4294967296.0f;
        for (size_t i = 0; i + 1 < n; ++i)
            if ((left -= s[i].area) < 0.0f) return s[i];
        return s[n - 1];
    }

    // What the leaves cover from each side, as an ellipsoid: exact along its axes (Heitz, Dupuy, Crassin, Dachsbacher:
    // The SGGX Microflake Distribution, 2015).
    static void Cover(const Sample* s, size_t n, float cell, float (&cover)[6]) {
        float m[6] = {};
        for (size_t i = 0; i < n; ++i) {
            const glm::vec3& v = s[i].normal;
            const float      w = s[i].area / (cell * cell);
            m[0] += w * v.x * v.x, m[1] += w * v.y * v.y, m[2] += w * v.z * v.z, m[3] += w * v.x * v.y, m[4] += w * v.x * v.z, m[5] += w * v.y * v.z;
        }
        const glm::mat3 axes = Axes(m);
        std::fill(std::begin(cover), std::end(cover), 0.0f);
        for (int k = 0; k < 3; ++k) {
            const glm::vec3 e = axes[k];
            float           seen = 0.0f;
            for (size_t i = 0; i < n; ++i) seen += s[i].area / (cell * cell) * std::abs(glm::dot(s[i].normal, e));
            seen *= seen;
            cover[0] += seen * e.x * e.x, cover[1] += seen * e.y * e.y, cover[2] += seen * e.z * e.z;
            cover[3] += seen * e.x * e.y, cover[4] += seen * e.x * e.z, cover[5] += seen * e.y * e.z;
        }
    }

    // The largest share of the area that is of one piece: a leaf hides nothing of itself.
    float Together(const Sample* s, size_t n, float area) const {
        std::vector<std::pair<uint32_t, float>> of;
        for (size_t i = 0; i < n; ++i) of.emplace_back(piece[s[i].triangle], s[i].area);
        std::sort(of.begin(), of.end());
        float most = 0.0f, sum = 0.0f;
        for (size_t i = 0; i < of.size(); ++i) {
            sum  = i > 0 && of[i].first == of[i - 1].first ? sum + of[i].second : of[i].second;
            most = std::max(most, sum);
        }
        return most / area;
    }

    // What is hidden inside a cell stays hidden in the larger ones.
    void Hide(const Sample* s, size_t n, const glm::uvec4& cover, std::vector<glm::vec2>& kept) const {
        const glm::vec2 a = glm::unpackHalf2x16(cover.x), b = glm::unpackHalf2x16(cover.y);
        float           all = 0.0f, seen = 0.0f;
        const glm::vec3 along[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        const float     raw[3] = {a.x, a.y, b.x}, side = glm::unpackHalf2x16(cover.w).x;
        for (int k = 0; k < 3; ++k) {
            const float drawn = LeafVoxels::Side(cover, along[k]) / side;
            all += std::sqrt(std::max(raw[k], 0.0f)), seen += drawn * drawn;
        }
        const float share = all > 0.0f ? std::min(seen / all, 1.0f) : 1.0f;
        for (size_t i = 0; i < n; ++i) kept[s[i].triangle] += s[i].area * glm::vec2(share, 1.0f);
    }

    void MakeVoxel(const Sample* s, size_t n, float cell) {
        float area = 0.0f;
        for (size_t i = 0; i < n; ++i) area += s[i].area;
        const Sample&      one = Pick(s, n, area);
        const ModelVertex &a = vertices[indices[3 * one.triangle]], &b = vertices[indices[3 * one.triangle + 1]], &c = vertices[indices[3 * one.triangle + 2]];
        const float        u = one.inside.x, v = one.inside.y, w = 1.0f - u - v;
        const auto         unit = [](const glm::vec3& x, const glm::vec3& other) { return glm::dot(x, x) > 1e-12f ? glm::normalize(x) : other; };
        ModelVertex        made;
        // (Not the middle of them: those stand in the grid's rows, and seen along a row one hides the next.)
        made.Position  = one.at;
        made.Normal    = unit(w * a.Normal + u * b.Normal + v * c.Normal, one.normal);
        made.TexCoord  = w * a.TexCoord + u * b.TexCoord + v * c.TexCoord;
        made.Tangent   = unit(w * a.Tangent + u * b.Tangent + v * c.Tangent, a.Tangent);
        made.Bitangent = unit(w * a.Bitangent + u * b.Bitangent + v * c.Bitangent, a.Bitangent);
        float cover[6];
        Cover(s, n, cell, cover);
        out.Voxels.push_back(made);
        out.Covers.push_back(LeafVoxels::PackCover(cover, cell, Together(s, n, area)));
    }

    static glm::vec4 Around(const std::vector<glm::vec3>& points, float more) {
        Box box;
        for (const glm::vec3& p : points) box.Add(p);
        float radius = 0.0f;
        for (const glm::vec3& p : points) radius = std::max(radius, glm::length(p - box.Centre()));
        return glm::vec4(box.Centre(), radius + more);
    }

    ClusterMeshLevel& LevelOf(uint32_t level) {
        if (out.Mesh.Levels.size() <= level) out.Mesh.Levels.resize(level + 1);
        return out.Mesh.Levels[level];
    }

    uint32_t AddCluster(const std::vector<uint32_t>& corners, const glm::vec4& bounds, uint32_t level) {
        ClusterMeshCluster c;
        c.FirstIndex    = static_cast<uint32_t>(out.Mesh.Indices.size());
        c.TriangleCount = static_cast<uint32_t>(corners.size() / 3);
        c.Bounds = c.LodBounds = bounds;
        c.Level         = level;
        out.Mesh.Indices.insert(out.Mesh.Indices.end(), corners.begin(), corners.end());
        out.Mesh.Clusters.push_back(c);
        ClusterMeshLevel& told = LevelOf(level);
        ++told.Clusters, told.Triangles += c.TriangleCount;
        return static_cast<uint32_t>(out.Mesh.Clusters.size() - 1);
    }

    void AddLeaves(Node& node) {
        for (size_t from = node.from; from < node.to; from += kClusterMax) {
            std::vector<uint32_t>  corners;
            std::vector<glm::vec3> points;
            for (size_t i = from; i < std::min(node.to, from + kClusterMax); ++i)
                for (int k = 0; k < 3; ++k) corners.push_back(indices[3 * static_cast<size_t>(order[i]) + static_cast<size_t>(k)]), points.push_back(At(order[i], k));
            node.clusters.push_back(AddCluster(corners, Around(points, 0.0f), 0));
        }
    }

    // The node's clusters are replaced by voxels of `cell`: a group, judged from the node's sphere.
    void Coarsen(Node& node, float cell, uint32_t level) {
        const uint32_t group = static_cast<uint32_t>(out.Mesh.Groups.size());
        for (uint32_t c : node.clusters) out.Mesh.Clusters[c].Group = group;
        ClusterMeshGroup g;
        g.LodBounds = node.sphere, g.ParentError = cell, g.ParentVoxels = 1;
        g.Level     = level - 1;
        g.Children  = static_cast<uint32_t>(node.clusters.size());
        node.clusters.clear();

        const uint32_t            input   = static_cast<uint32_t>(vertices.size());
        const std::vector<Sample> samples = Samples(node.from, node.to, cell);
        std::vector<uint32_t>     corners;
        std::vector<glm::vec3>    points;
        for (size_t i = node.from; i < node.to; ++i) kept[order[i]] = glm::vec2(0.0f);
        for (size_t i = 0; i < samples.size();) {
            size_t to = i + 1;
            while (to < samples.size() && samples[to].cell == samples[i].cell) ++to;
            MakeVoxel(&samples[i], to - i, cell);
            corners.insert(corners.end(), 3, input + static_cast<uint32_t>(out.Voxels.size() - 1));
            points.push_back(out.Voxels.back().Position);
            Hide(&samples[i], to - i, out.Covers.back(), kept);
            i = to;
            if (corners.size() < 3 * kClusterMax && i < samples.size()) continue;
            const uint32_t      made = AddCluster(corners, Around(points, cell), level);
            ClusterMeshCluster& c    = out.Mesh.Clusters[made];
            c.LodBounds = node.sphere, c.LodError = cell, c.Voxels = 1;
            node.clusters.push_back(made);
            corners.clear(), points.clear();
        }
        for (size_t i = node.from; i < node.to; ++i)
            if (const glm::vec2& k = kept[order[i]]; k.y > 0.0f) shows[order[i]] *= k.x / k.y;
        g.Parents = static_cast<uint32_t>(node.clusters.size());
        out.Mesh.Groups.push_back(g);
        ++LevelOf(level - 1).Groups;
        LevelOf(level).MaxError = cell;
    }

    // Never less than its parts' spheres, so that no part is judged nearer than the whole.
    glm::vec4 Enclose(const Node* from, const Node* to) const {
        glm::vec3 centre(0.0f);
        for (const Node* n = from; n != to; ++n) centre += glm::vec3(n->sphere) / static_cast<float>(to - from);
        float radius = 0.0f;
        for (const Node* n = from; n != to; ++n) radius = std::max(radius, glm::length(glm::vec3(n->sphere) - centre) + n->sphere.w);
        return Within(glm::vec4(centre, radius * (1.0f + 1e-5f)));
    }
    glm::vec4 Within(const glm::vec4& s) const { return glm::length(glm::vec3(s - whole)) + s.w > whole.w ? whole : s; }

    void Prepare() {
        const size_t           triangles = indices.size() / 3;
        std::vector<glm::vec3> at;
        Box                    box;
        for (const ModelVertex& v : vertices) at.push_back(v.Position);
        for (uint32_t i : indices) box.Add(at[i]);
        corner = box.lo;
        float radius = 0.0f, area = 0.0f;
        for (uint32_t i : indices) radius = std::max(radius, glm::length(at[i] - box.Centre()));
        whole = glm::vec4(box.Centre(), radius * (1.0f + 1e-5f));

        const Pieces pieces(at, indices.data(), triangles);
        shows.resize(triangles), kept.resize(triangles);
        piece = pieces.of;
        std::vector<uint64_t> key(triangles);
        const glm::vec3       reach = glm::max(box.hi - box.lo, glm::vec3(1e-9f));
        const float           scale = 2097151.0f / std::max(reach.x, std::max(reach.y, reach.z));
        for (uint32_t t = 0; t < triangles; ++t) {
            shows[t] = pieces.closed[pieces.of[t]] ? 0.5f : 1.0f;
            area += 0.5f * glm::length(glm::cross(At(t, 1) - At(t, 0), At(t, 2) - At(t, 0)));
            key[t] = Interleave(glm::uvec3(((At(t, 0) + At(t, 1) + At(t, 2)) / 3.0f - corner) * scale));
        }
        order.resize(triangles);
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return key[a] < key[b]; });
        side = std::sqrt(area / static_cast<float>(triangles));  // (as large as a triangle: too small, most often)
    }

    void Run() {
        Prepare();
        const size_t triangles = order.size();
        while (CellsAt(side) > static_cast<size_t>(kFewer * static_cast<float>(triangles)) && side < 0.5f * whole.w) side *= 1.25f;

        std::vector<Node> nodes;
        for (size_t from = 0; from < triangles; from += kFirstClusters * kClusterMax) {
            Node n;
            n.from = from, n.to = std::min(triangles, from + kFirstClusters * kClusterMax);
            std::vector<glm::vec3> points;
            for (size_t i = n.from; i < n.to; ++i)
                for (int k = 0; k < 3; ++k) points.push_back(At(order[i], k));
            n.sphere = Within(Around(points, 0.0f));
            AddLeaves(n);
            nodes.push_back(std::move(n));
        }
        // (A leaf cluster's own error is nothing, whatever sphere it is judged from.)
        float cell = side;
        for (uint32_t level = 1; level < kMaxLevels && cell < whole.w; ++level, cell *= 2.0f) {
            for (Node& n : nodes) Coarsen(n, cell, level);
            if (nodes.size() == 1 && nodes[0].clusters.size() == 1) break;
            std::vector<Node> joined;
            for (size_t i = 0; i < nodes.size(); i += kJoined) {
                const size_t to = std::min(nodes.size(), i + kJoined);
                Node         n;
                n.from = nodes[i].from, n.to = nodes[to - 1].to;
                n.sphere = Enclose(&nodes[i], &nodes[i] + (to - i));
                for (size_t k = i; k < to; ++k) n.clusters.insert(n.clusters.end(), nodes[k].clusters.begin(), nodes[k].clusters.end());
                joined.push_back(std::move(n));
            }
            nodes = std::move(joined);
        }
        for (const Node& n : nodes) {  // the coarsest: in a group that became nothing
            ClusterMeshGroup root;
            root.LodBounds = n.sphere, root.ParentError = ClusterMesh::kRootError;
            root.Level     = static_cast<uint32_t>(out.Mesh.Levels.size() - 1);
            root.Children  = static_cast<uint32_t>(n.clusters.size());
            for (uint32_t c : n.clusters) out.Mesh.Clusters[c].Group = static_cast<uint32_t>(out.Mesh.Groups.size());
            out.Mesh.Groups.push_back(root);
            ++out.Mesh.Levels.back().Groups;
        }
    }
};

}  // namespace

bool LeafVoxels::Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SE_LEAF_VOXELS");
        return v && v[0] == '1';
    }();
    return on;
}

float& LeafVoxels::Pixels() {
    static float pixels = 1.0f;
    return pixels;
}

bool LeafVoxels::Suits(const ClusterMeshInput& in) {
    if (!in.Positions || !in.Indices || in.IndexCount < 6 * kLeastPieces) return false;
    std::vector<glm::vec3> at(in.VertexCount);
    Box                    box;
    for (size_t v = 0; v < in.VertexCount; ++v) {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const char*>(in.Positions) + v * in.PositionStride);
        at[v]          = {p[0], p[1], p[2]};
        box.Add(at[v]);
    }
    const Pieces pieces(at, in.Indices, in.IndexCount / 3);
    std::vector<float> radius = pieces.radius;
    if (radius.size() < kLeastPieces) return false;
    std::nth_element(radius.begin(), radius.begin() + radius.size() / 2, radius.end());
    return radius[radius.size() / 2] <= kSmallPiece * 0.5f * glm::length(box.hi - box.lo);
}

LeafVoxelMesh LeafVoxels::Build(const std::vector<ModelVertex>& vertices, const std::vector<uint32_t>& indices) {
    SE_LOAD_SCOPE("LeafVoxels::Build");
    LeafVoxelMesh out;
    if (vertices.size() < 3 || indices.size() < 3) return out;
    Hasher key;
    key.Add(vertices.data(), vertices.size() * sizeof(ModelVertex)).Add(indices.data(), indices.size() * sizeof(uint32_t));
    if (CacheBlob blob = DiskCache::Open("leafvoxels", kCacheVersion, key.Value())) {
        BlobReader in(blob.Data(), blob.Size());
        in.Vec(out.Mesh.Indices), in.Vec(out.Mesh.Clusters), in.Vec(out.Mesh.Groups), in.Vec(out.Mesh.Levels), in.Vec(out.Voxels), in.Vec(out.Covers);
        if (in.AtEnd()) return out;
        out = {};
    }
    Builder{vertices, indices, out}.Run();
    BlobWriter blob;
    blob.Vec(out.Mesh.Indices), blob.Vec(out.Mesh.Clusters), blob.Vec(out.Mesh.Groups), blob.Vec(out.Mesh.Levels), blob.Vec(out.Voxels), blob.Vec(out.Covers);
    DiskCache::Write("leafvoxels", kCacheVersion, key.Value(), blob.bytes.data(), blob.bytes.size());
    return out;
}

glm::uvec4 LeafVoxels::PackCover(const float (&cover)[6], float side, float together) {
    return {glm::packHalf2x16({cover[0], cover[1]}), glm::packHalf2x16({cover[2], cover[3]}), glm::packHalf2x16({cover[4], cover[5]}), glm::packHalf2x16({side, together})};
}

float LeafVoxels::Side(const glm::uvec4& cover, const glm::vec3& v) {
    const glm::vec2 a = glm::unpackHalf2x16(cover.x), b = glm::unpackHalf2x16(cover.y), c = glm::unpackHalf2x16(cover.z);
    const float     across = a.x * v.x * v.x + a.y * v.y * v.y + b.x * v.z * v.z + 2.0f * (b.y * v.x * v.y + c.x * v.x * v.z + c.y * v.y * v.z);
    const float     all = std::sqrt(std::max(across, 0.0f));
    const glm::vec2 d   = glm::unpackHalf2x16(cover.w);  // the cell's side, the share of one leaf
    // One leaf covers its place whole; the others, laid at random, hide some of each other (Beer's law).
    return d.x * std::sqrt(1.0f - (1.0f - std::min(d.y * all, 1.0f)) * std::exp((d.y - 1.0f) * all));
}

}  // namespace se
