#include "engine/renderer/LeafVoxels.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

#include <gtc/packing.hpp>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/SeenArea.h"
#include "engine/resources/ModelData.h"
#include "MeshPieces.h"

namespace se {

namespace {

constexpr uint32_t kCacheVersion   = 50;
constexpr uint32_t kClusterMax     = ClusterMesh::kMaxTriangles;
constexpr size_t   kFirstClusters  = 16;    // clusters of leaves the finest voxels of a node stand for
constexpr size_t   kJoined         = 4;     // nodes that become one a level up: cells twice as large are about a quarter as many
constexpr float    kFewer          = 0.5f;  // of the leaves' triangles: at most so many voxels in the finest level
constexpr uint32_t kMaxLevels      = 16;
// Voxels stand at random points of their cells, so those of full cells side by side lie partly over each other: how much
// more they are drawn. Measured on two firs and two broad-leaved trees, up to 20 cm cells: covered 97 to 102 % of what the plant does.
constexpr float    kLaidOver       = 0.14f;
constexpr float    kCube           = 2.0f;  // more than the share of one leaf: the voxel is a cube
constexpr float    kFills          = 0.6f;  // of a box: a solid part that covers less of it is drawn as leaves are
constexpr float    kUnseen         = 0.001f;  // of its area: what a triangle counts for in its cell's colour though no side shows it
constexpr float    kClosed         = 0.2f;  // of its area: a crown's piece whose sides come to less than this together has a back for its front
constexpr float    kWall           = 0.8f;  // of a cell: a solid part less wide than this gives way to the leaves round it
constexpr float    kKeeps          = 0.9f;  // of its surface: a part simplified to less is drawn better by voxels
// Of a cell's side squared: wood alone in a cell that shows less than this from every side is thin (Thinned). No more,
// or a trunk's box could be among them: one that Fills shows 0.22 at least.
constexpr float    kThinWood       = 0.2f;
constexpr float    kVoxelPixels    = LeafVoxels::kVoxelPixels;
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

using pieces::Box;
using pieces::Pieces;

glm::uvec3 CellOf(uint64_t bits) {
    glm::uvec3 c(0u);
    for (int i = 0; i < 63; ++i) c[i % 3] |= static_cast<uint32_t>(bits >> i & 1u) << i / 3;
    return c;
}

// The polygon without what lies on the wrong side of `at` along an axis (Sutherland and Hodgman: Reentrant Polygon Clipping, 1974).
void CutOff(std::vector<glm::vec3>& polygon, int axis, float way, float at) {
    std::vector<glm::vec3> left;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const glm::vec3 &a = polygon[i], &b = polygon[(i + 1) % polygon.size()];
        const float      in = way * (a[axis] - at), next = way * (b[axis] - at);
        if (in >= 0.0f) left.push_back(a);
        if (in * next < 0.0f) left.push_back(a + (b - a) * (in / (in - next)));
    }
    polygon.swap(left);
}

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

// A solid part's levels up to the last that gives way to voxels of `cell`, all of it together. (Each error under the
// cell's by kVoxelPixels: a level never gives way after the voxels are drawn.)
ClusterMesh UpTo(const ClusterMesh& in, float cell, const glm::vec4& sphere) {
    const float           error = cell / kVoxelPixels;
    ClusterMesh           out;
    std::vector<uint32_t> number(in.Groups.size(), 0xFFFFFFFFu);
    for (const ClusterMeshCluster& c : in.Clusters) {
        if (c.LodError >= error) continue;
        uint32_t& g = number[c.Group];
        if (g == 0xFFFFFFFFu) {
            g = static_cast<uint32_t>(out.Groups.size());
            out.Groups.push_back(in.Groups[c.Group]);
            ClusterMeshGroup& group = out.Groups.back();
            group.Children          = 0;
            if (group.ParentError >= error) group.ParentError = cell, group.LodBounds = sphere, group.ParentVoxels = 1, group.Parents = 0;
            if (out.Levels.size() <= group.Level) out.Levels.resize(group.Level + 1);
            ++out.Levels[group.Level].Groups;
        }
        ++out.Groups[g].Children;
        out.Clusters.push_back(c);
        out.Clusters.back().Group      = g;
        out.Clusters.back().FirstIndex = static_cast<uint32_t>(out.Indices.size());
        out.Indices.insert(out.Indices.end(), in.Indices.begin() + c.FirstIndex, in.Indices.begin() + c.FirstIndex + 3 * c.TriangleCount);
        if (out.Levels.size() <= c.Level) out.Levels.resize(c.Level + 1);
        ClusterMeshLevel& told = out.Levels[c.Level];
        ++told.Clusters, told.Triangles += c.TriangleCount, told.MaxError = std::max(told.MaxError, c.LodError);
    }
    return out;
}

// The triangles drawn where an error of `error` may show.
size_t TrianglesAt(const ClusterMesh& mesh, float error) {
    size_t n = 0;
    for (const ClusterMeshCluster& c : mesh.Clusters)
        if (c.LodError < error && mesh.Groups[c.Group].ParentError >= error) n += c.TriangleCount;
    return n;
}

// The share of its surface the mesh keeps there: a thin branch simplified is thinner, or gone.
float KeptAt(const ClusterMesh& mesh, const std::vector<ModelVertex>& vertices, float error) {
    float whole = 0.0f, kept = 0.0f;
    for (const ClusterMeshCluster& c : mesh.Clusters) {
        const bool drawn = c.LodError < error && mesh.Groups[c.Group].ParentError >= error;
        if (!drawn && c.Level > 0) continue;
        float area = 0.0f;
        for (uint32_t i = c.FirstIndex; i < c.FirstIndex + 3 * c.TriangleCount; i += 3) {
            const glm::vec3 &p = vertices[mesh.Indices[i]].Position, &q = vertices[mesh.Indices[i + 1]].Position, &o = vertices[mesh.Indices[i + 2]].Position;
            area += glm::length(glm::cross(q - p, o - p));
        }
        whole += c.Level == 0 ? area : 0.0f, kept += drawn ? area : 0.0f;
    }
    return whole > 0.0f ? kept / whole : 1.0f;
}

struct Builder {
    const std::vector<LeafVoxelPart>& parts;
    std::vector<LeafVoxelMesh>&       outs;   // one a part

    std::vector<ModelVertex> vertices;        // the parts', one after another
    std::vector<uint32_t>    indices;
    std::vector<uint32_t>    firstVertex;     // a part's first in `vertices`
    std::vector<uint32_t>    partOf;          // a triangle's
    std::vector<uint8_t>     loose;           // a part: 1 of small separate pieces, 0 solid
    std::vector<uint8_t>     crown;           // a part: 1 of leaves; a thin branch drawn as leaves are is loose and not of the crown
    std::vector<ClusterMesh> solids;          // a solid part's own levels
    std::vector<uint32_t>    levelsBelow;     // a part: how many more levels than the others it has before its first voxels
    uint32_t                 joined = kMaxLevels;  // the first level with the solid parts in it

    std::vector<uint32_t> order;    // the triangles, neighbours together
    std::vector<uint32_t> piece;    // a triangle's
    std::vector<uint8_t>  closed;   // a piece: 1 where it is of a crown and has a back for its front (a twig, not a leaf)
    std::vector<float>    outside;  // ... the share of its area that shows from outside the plant (SeenArea.h)
    std::vector<float>    shows;    // ... how much of it covers anything: less where the cells of the level below hide some
                                    // of what is in them
    glm::vec3             corner{0.0f};
    glm::vec4             whole{0.0f};
    float                 side = 0.0f;  // of the finest cells

    std::vector<glm::vec2> kept;  // Coarsen's: of a triangle's area, what its cells show and all of it

    struct Node {
        size_t                from = 0, to = 0;  // its triangles, in `order`
        glm::vec4             sphere{0.0f};
        std::vector<std::vector<uint32_t>> clusters;  // of each part: what is drawn of it at this level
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

    // A centre sample can miss one end of a long thin triangle. Integrate each clipped
    // piece so a stem that crosses a cell boundary contributes to both sides.
    void SampleWood(uint32_t t, float cell, std::vector<Sample>& out) const {
        const glm::vec3 a = At(t, 0), b = At(t, 1), c = At(t, 2);
        const glm::uvec3 lo(glm::max((glm::min(a, glm::min(b, c)) - corner) / cell, glm::vec3(0.0f)));
        const glm::uvec3 hi(glm::max((glm::max(a, glm::max(b, c)) - corner) / cell, glm::vec3(0.0f)));
        const glm::vec3 count = glm::vec3(hi - lo) + 1.0f;
        if (lo == hi || count.x * count.y * count.z > kMostSamples) return SampleTriangle(t, cell, out);
        const glm::vec3 normal = glm::cross(b - a, c - a);
        const float twice = glm::length(normal);
        if (!(twice > 0.0f)) return;
        const glm::vec3 unit = normal / twice;
        std::vector<glm::vec3> cut;
        for (uint32_t z = lo.z; z <= hi.z; ++z)
            for (uint32_t y = lo.y; y <= hi.y; ++y)
                for (uint32_t x = lo.x; x <= hi.x; ++x) {
                    const glm::uvec3 index(x, y, z);
                    const glm::vec3 lower = corner + glm::vec3(index) * cell;
                    cut.assign({a, b, c});
                    for (int k = 0; k < 3 && !cut.empty(); ++k) {
                        if (lo[k] == hi[k]) continue;
                        CutOff(cut, k, 1.0f, lower[k]);
                        CutOff(cut, k, -1.0f, lower[k] + cell);
                    }
                    float area = 0.0f;
                    glm::vec3 sum(0.0f);
                    for (size_t i = 2; i < cut.size(); ++i) {
                        const float weight = glm::length(glm::cross(cut[i - 1] - cut[0], cut[i] - cut[0]));
                        area += weight;
                        sum += weight * (cut[0] + cut[i - 1] + cut[i]);
                    }
                    if (!(area > 0.0f)) continue;
                    const glm::vec3 point = sum / (3.0f * area);
                    const float u = glm::clamp(glm::dot(glm::cross(point - a, c - a), unit) / twice, 0.0f, 1.0f);
                    const float v = glm::clamp(glm::dot(glm::cross(b - a, point - a), unit) / twice, 0.0f, 1.0f - u);
                    out.push_back({Interleave(index), point, unit, 0.5f * area * shows[t], t, {u, v}});
                }
    }

    // `solids`: of the solid parts too.
    std::vector<Sample> Samples(size_t from, size_t to, float cell, bool solids, bool grid = false) const {
        std::vector<Sample> samples;
        for (size_t i = from; i < to; ++i) {
            const uint32_t t = order[i];
            if (loose[partOf[t]]) SampleTriangle(t, cell, samples);
            else if (grid) SampleWood(t, cell, samples);
            else if (solids) SampleTriangle(t, cell, samples);
        }
        std::stable_sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.cell < b.cell; });
        return samples;
    }

    size_t CellsAt(float cell) const {
        const std::vector<Sample> samples = Samples(0, order.size(), cell, false);
        size_t                    cells = 0;
        for (size_t i = 0; i < samples.size(); ++i) cells += i == 0 || samples[i].cell != samples[i - 1].cell;
        return cells;
    }

    // The voxels the solid parts add to the loose ones' at this size.
    size_t CellsOfSolidsAlone(float cell) const {
        const std::vector<Sample> samples = Samples(0, order.size(), cell, true);
        size_t                    cells   = 0;
        for (size_t i = 0; i < samples.size();) {
            bool         any = false;
            const size_t from = i;
            for (; i < samples.size() && samples[i].cell == samples[from].cell; ++i) any = any || loose[partOf[samples[i].triangle]];
            cells += !any;
        }
        return cells;
    }

    // One of the samples, each as likely as what shows of the leaf it stands for is large: its normal and colour are right on
    // average over many voxels (Cook, Halstead, Planck, Ryu: Stochastic Simplification of Aggregate Detail, 2007).
    const Sample& Pick(const Sample* s, size_t n) const {
        float all = 0.0f;
        for (size_t i = 0; i < n; ++i) all += Outside(s[i]);
        float left = all * static_cast<float>(Scatter(static_cast<uint32_t>(s->cell ^ s->cell >> 32) + s->triangle)) / 4294967296.0f;
        for (size_t i = 0; i + 1 < n; ++i)
            if ((left -= Outside(s[i])) < 0.0f) return s[i];
        return s[n - 1];
    }
    float Outside(const Sample& s) const { return s.area * std::max(outside[s.triangle], kUnseen); }

    glm::vec3 Across(uint32_t t) const { return glm::cross(At(t, 1) - At(t, 0), At(t, 2) - At(t, 0)); }

    void FindOutside(const std::vector<glm::vec3>& at) {
        outside = SeenArea(at, indices, whole);
        for (uint32_t t = 0; t < outside.size(); ++t) {
            const float area = 0.5f * glm::length(Across(t));
            outside[t]       = area > 0.0f ? outside[t] / area : 0.0f;
        }
    }

    void FindClosed(size_t pieces) {
        std::vector<glm::vec4> sides(pieces, glm::vec4(0.0f));  // the sum of its triangles' areas with their normals, and without
        std::vector<uint8_t>   solid(pieces, 0);
        for (uint32_t t = 0; t < piece.size(); ++t) {
            const glm::vec3 across = Across(t);
            sides[piece[t]] += glm::vec4(across, glm::length(across));
            solid[piece[t]] |= !loose[partOf[t]];
        }
        for (size_t i = 0; i < pieces; ++i) closed.push_back(!solid[i] && glm::length(glm::vec3(sides[i])) < kClosed * sides[i].w);
    }

    // What the leaves cover from each side, as an ellipsoid: exact along its axes (Heitz, Dupuy, Crassin, Dachsbacher:
    // The SGGX Microflake Distribution, 2015).
    // Of one piece what faces one way hides what faces the other: a needle's far side covers nothing more.
    void Cover(const Sample* s, size_t n, float cell, float (&cover)[6]) const {
        float m[6] = {};
        for (size_t i = 0; i < n; ++i) {
            const glm::vec3& v = s[i].normal;
            const float      w = s[i].area / (cell * cell);
            m[0] += w * v.x * v.x, m[1] += w * v.y * v.y, m[2] += w * v.z * v.z, m[3] += w * v.x * v.y, m[4] += w * v.x * v.z, m[5] += w * v.y * v.z;
        }
        const glm::mat3       axes = Axes(m);
        std::vector<uint32_t> of(n);  // the samples, a piece's together
        std::iota(of.begin(), of.end(), 0u);
        std::sort(of.begin(), of.end(), [&](uint32_t a, uint32_t b) { return piece[s[a].triangle] < piece[s[b].triangle]; });
        std::fill(std::begin(cover), std::end(cover), 0.0f);
        for (int k = 0; k < 3; ++k) {
            const glm::vec3 e = axes[k];
            float           seen = 0.0f;
            for (size_t i = 0; i < n;) {
                float          ways[2] = {};
                const uint32_t one     = piece[s[of[i]].triangle];
                for (; i < n && piece[s[of[i]].triangle] == one; ++i) {
                    const float facing = s[of[i]].area / (cell * cell) * glm::dot(s[of[i]].normal, e);
                    ways[facing < 0.0f] += std::abs(facing);
                }
                // (Front and back may be in two cells: a half for each, or a twig across them is drawn twice.)
                seen += closed[one] ? 0.5f * (ways[0] + ways[1]) : std::max(ways[0], ways[1]);
            }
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
        if (glm::vec3 half; LeafVoxels::IsBox(cover, half)) {
            for (size_t i = 0; i < n; ++i) kept[s[i].triangle] += glm::vec2(s[i].area);
            return;
        }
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

    // What there is of the solid parts in a cell: their triangles cut off at its sides.
    Box BoxOf(const Sample* s, size_t n, float cell) const {
        const glm::vec3        lo = corner + glm::vec3(CellOf(s[0].cell)) * cell;
        std::vector<glm::vec3> cut;
        Box                    box;
        for (size_t i = 0; i < n; ++i) {
            if (loose[partOf[s[i].triangle]] || (i > 0 && s[i].triangle == s[i - 1].triangle)) continue;
            cut.assign({At(s[i].triangle, 0), At(s[i].triangle, 1), At(s[i].triangle, 2)});
            for (int side = 0; side < 6; ++side) CutOff(cut, side / 2, side % 2 ? -1.0f : 1.0f, lo[side / 2] + (side % 2 ? cell : 0.0f));
            for (const glm::vec3& at : cut) box.Add(at);
            box.Add(s[i].at);
        }
        return box;
    }

    // Whether what is in the box covers most of it.
    static bool Fills(const float (&cover)[6], const glm::vec3& size) {
        const float covered = std::sqrt(cover[0]) + std::sqrt(cover[1]) + std::sqrt(cover[2]);
        return covered > kFills * (size.y * size.z + size.x * size.z + size.x * size.y);
    }
    // Whether a box is as wide as the cell (a wall, a trunk), or it is a thin branch.
    static bool Wide(const glm::vec3& size) {
        return size.x + size.y + size.z - std::min(size.x, std::min(size.y, size.z)) - std::max(size.x, std::max(size.y, size.z)) > kWall;
    }

    // One of a solid part's where those are as wide as the cell (a leaf in its place would leave a hole in a trunk), else of all.
    const Sample& PickPart(const Sample* s, size_t n, float cell, float (&woodCover)[6]) const {
        std::vector<Sample> solid;
        std::copy_if(s, s + n, std::back_inserter(solid), [&](const Sample& x) { return !loose[partOf[x.triangle]]; });
        if (solid.empty() || solid.size() == n) return Pick(s, n);
        Cover(solid.data(), solid.size(), cell, woodCover);
        const Box       box  = BoxOf(solid.data(), solid.size(), cell);
        const glm::vec3 size = (box.hi - box.lo) / cell;
        // A continuous stem or one that would survive thinning must not be displaced by a leaf.
        const bool stem = LeafVoxels::GridWood() && size.y >= kWall && woodCover[0] + woodCover[2] >= kThinWood * kThinWood;
        if (!stem && (!Wide(size) || !Fills(woodCover, size))) return Pick(s, n);
        const Sample& one = Pick(solid.data(), solid.size());
        return *std::find_if(s, s + n, [&](const Sample& x) { return x.triangle == one.triangle && x.inside == one.inside; });
    }

    // How many times its area a cell's voxel is drawn with; 0: the cell has none. A thin branch alone in its cells takes a
    // voxel in each and shows little in any: one in so many of them is kept, as much larger, and the plant covers the same.
    float Thinned(const Sample* s, size_t n, float cell, const float (&cover)[6]) const {
        if (!LeafVoxels::ThinsWood()) return 1.0f;
        for (size_t i = 0; i < n; ++i)
            if (crown[partOf[s[i].triangle]]) return 1.0f;
        const float most = std::sqrt(cover[0] + cover[1] + cover[2]);  // no side shows more of the cell
        if (most >= kThinWood || most <= 0.0f) return 1.0f;
        // A distant trunk can be much narrower than a cell. Dropping one full-height
        // section would disconnect it even when its projected area is small.
        if (LeafVoxels::GridWood() && !loose[partOf[s->triangle]]) {
            const Box bounds = BoxOf(s, n, cell);
            if (bounds.hi.y - bounds.lo.y >= cell * (1.0f - 1e-5f)) return 1.0f;
        }
        const float kept = most / kThinWood;
        const float drew = static_cast<float>(Scatter(static_cast<uint32_t>(s->cell ^ s->cell >> 32) ^ 0x9E3779B9u)) / 4294967296.0f;
        return drew < kept ? 1.0f / kept : 0.0f;
    }

    // What the cell's voxel covers (Cover, as large as Thinned has it). False: the cell has no voxel.
    bool CoverOf(const Sample* s, size_t n, float cell, float (&cover)[6]) const {
        Cover(s, n, cell, cover);
        const float larger = Thinned(s, n, cell, cover);
        for (float& c : cover) c *= larger * larger;  // (what it shows from a side is the root of these)
        return larger > 0.0f;
    }

    // A centre and half lengths on a binary grid remain exact in the half-float cover. Round the two
    // ends independently, inside the cell, so neighbouring boxes cannot grow into each other.
    static void FitWood(Box& box, const glm::vec3& lower, float cell) {
        const float step = 2.0f * LeafVoxels::WoodStep(cell);
        const glm::vec3 lo = glm::ceil(lower / step), hi = glm::floor((lower + cell) / step);
        box.lo = step * glm::clamp(glm::round(box.lo / step), lo, hi - 1.0f);
        box.hi = step * glm::clamp(glm::round(box.hi / step), box.lo / step + 1.0f, hi);
    }

    // The part it is of.
    uint32_t MakeVoxel(const Sample* s, size_t n, float cell, const float (&cover)[6]) {
        float area = 0.0f;
        for (size_t i = 0; i < n; ++i) area += s[i].area;
        // In mixed cells PickPart replaces the total cover with that of the wood alone.
        float visible[6];
        std::copy_n(cover, 6, visible);
        const Sample&      one = PickPart(s, n, cell, visible);
        const ModelVertex &a = vertices[indices[3 * one.triangle]], &b = vertices[indices[3 * one.triangle + 1]], &c = vertices[indices[3 * one.triangle + 2]];
        const float        u = one.inside.x, v = one.inside.y, w = 1.0f - u - v;
        const auto         unit = [](const glm::vec3& x, const glm::vec3& other) { return glm::dot(x, x) > 1e-12f ? glm::normalize(x) : other; };
        ModelVertex        made;
        const uint32_t part = partOf[one.triangle];
        // (Not the middle of a cell's leaves: those stand in the grid's rows, and seen along a row one hides the next.)
        made.Position  = one.at;
        made.Normal    = unit(w * a.Normal + u * b.Normal + v * c.Normal, one.normal);
        made.TexCoord  = w * a.TexCoord + u * b.TexCoord + v * c.TexCoord;
        made.Tangent   = unit(w * a.Tangent + u * b.Tangent + v * c.Tangent, a.Tangent);
        made.Bitangent = unit(w * a.Bitangent + u * b.Bitangent + v * c.Bitangent, a.Bitangent);
        outs[part].Voxels.push_back(made);
        const uint32_t nearest = w >= u && w >= v ? 0 : u >= v ? 1 : 2;
        outs[part].From.push_back(indices[3 * one.triangle + nearest] - firstVertex[part]);
        Box box = loose[part] ? Box{} : BoxOf(s, n, cell);
        const bool wood = !loose[part] && LeafVoxels::GridWood();
        if (wood) {
            const glm::vec3 lower = corner + glm::vec3(CellOf(s[0].cell)) * cell;
            const glm::vec3 span = (box.hi - box.lo) / cell;
            if (!Wide(span) || !Fills(visible, span)) {
                // A clipped cylinder has no caps. Match the side projections along the
                // two transverse axes and leave the ends of the stem in place.
                const int major = span.y >= kWall || (span.y >= span.x && span.y >= span.z) ? 1 : (span.x > span.z ? 0 : 2);
                // A root or a twig may touch the boundary far from the stem. Fit around
                // the area centroid instead of pinning the entire face to that outlier.
                glm::vec3 centre(0.0f);
                float weight = 0.0f;
                bool singleStem = true;
                for (size_t i = 0; i < n; ++i) {
                    if (loose[partOf[s[i].triangle]]) continue;
                    singleStem &= piece[s[i].triangle] == piece[one.triangle];
                    centre += s[i].area * s[i].at;
                    weight += s[i].area;
                }
                centre = weight > 0.0f ? centre / weight : box.Centre();
                // A round stem of radius r has transverse variance r*r/2 on its surface.
                // Subtract the linear tilt so a diagonal twig does not turn into a wall.
                glm::vec3 square(0.0f), along(0.0f);
                // With separate twigs the variance measures the empty space between them.
                if (singleStem && weight > 0.0f) {
                    for (size_t i = 0; i < n; ++i) {
                        if (loose[partOf[s[i].triangle]]) continue;
                        const glm::vec3 d = (s[i].at - centre) / cell;
                        square += s[i].area * d * d;
                        along += s[i].area * d * d[major];
                    }
                    square /= weight;
                    along /= weight;
                }
                for (int axis = 0; axis < 3; ++axis) {
                    if (axis == major || span[major] <= 0.0f) continue;
                    const int side = 3 - axis - major;
                    const float tilt = square[major] > 0.0f ? along[axis] * along[axis] / square[major] : 0.0f;
                    const float spread = std::sqrt(8.0f * std::max(0.0f, square[axis] - tilt));
                    const float width = std::max(std::sqrt(visible[side]) / span[major], spread);
                    const float extent = cell * std::min(span[axis], width);
                    const float left = std::max(box.lo[axis], std::min(centre[axis] - 0.5f * extent, box.hi[axis] - extent));
                    box.lo[axis] = left;
                    box.hi[axis] = left + extent;
                }
            }
            FitWood(box, lower, cell);
        }
        if (!loose[part]) outs[part].Voxels.back().Position = box.Centre();  // (a thin trunk stays straight)
        const glm::vec3 size = (box.hi - box.lo) / cell;
        if (!wood && (loose[part] || !Wide(size) || !Fills(cover, size))) {
            outs[part].Covers.push_back(LeafVoxels::PackCover(cover, cell, Together(s, n, area) + (LeafVoxels::Cubes() ? kCube : 0.0f)));
        } else {
            glm::uvec4 record = LeafVoxels::PackBox(0.5f * (box.hi - box.lo));
            if (wood) record.z = 1u;
            outs[part].Covers.push_back(record);
        }
        return part;
    }

    static glm::vec4 Around(const std::vector<glm::vec3>& points, float more) {
        Box box;
        for (const glm::vec3& p : points) box.Add(p);
        float radius = 0.0f;
        for (const glm::vec3& p : points) radius = std::max(radius, glm::length(p - box.Centre()));
        return glm::vec4(box.Centre(), radius + more);
    }

    ClusterMeshLevel& LevelOf(uint32_t part, uint32_t level) {
        std::vector<ClusterMeshLevel>& levels = outs[part].Mesh.Levels;
        if (levels.size() <= level) levels.resize(level + 1);
        return levels[level];
    }

    uint32_t AddCluster(uint32_t part, const std::vector<uint32_t>& corners, const glm::vec4& bounds, uint32_t level) {
        LeafVoxelMesh&     out = outs[part];
        ClusterMeshCluster c;
        c.FirstIndex    = static_cast<uint32_t>(out.Mesh.Indices.size());
        c.TriangleCount = static_cast<uint32_t>(corners.size() / 3);
        c.Bounds = c.LodBounds = bounds;
        c.Level         = level;
        out.Mesh.Indices.insert(out.Mesh.Indices.end(), corners.begin(), corners.end());
        out.Mesh.Clusters.push_back(c);
        ClusterMeshLevel& told = LevelOf(part, level);
        ++told.Clusters, told.Triangles += c.TriangleCount;
        return static_cast<uint32_t>(out.Mesh.Clusters.size() - 1);
    }

    void AddLeaves(Node& node) {
        node.clusters.resize(parts.size());
        std::vector<std::vector<uint32_t>> of(parts.size());
        for (size_t i = node.from; i < node.to; ++i)
            if (loose[partOf[order[i]]]) of[partOf[order[i]]].push_back(order[i]);
        for (uint32_t part = 0; part < parts.size(); ++part)
            for (size_t from = 0; from < of[part].size(); from += kClusterMax) {
                std::vector<uint32_t>  corners;
                std::vector<glm::vec3> points;
                for (size_t i = from; i < std::min(of[part].size(), from + kClusterMax); ++i)
                    for (int k = 0; k < 3; ++k)
                        corners.push_back(indices[3 * static_cast<size_t>(of[part][i]) + static_cast<size_t>(k)] - firstVertex[part]), points.push_back(At(of[part][i], k));
                node.clusters[part].push_back(AddCluster(part, corners, Around(points, 0.0f), 0));
            }
    }

    // What is drawn of the part in this node gives way to voxels of `cell`.
    void CloseGroup(uint32_t part, const Node& node, float cell, uint32_t level) {
        ClusterMesh& mesh = outs[part].Mesh;
        for (uint32_t c : node.clusters[part]) mesh.Clusters[c].Group = static_cast<uint32_t>(mesh.Groups.size());
        ClusterMeshGroup g;
        g.LodBounds = node.sphere, g.ParentError = cell, g.ParentVoxels = 1;
        g.Level     = level - 1 + levelsBelow[part];
        g.Children  = static_cast<uint32_t>(node.clusters[part].size());
        mesh.Groups.push_back(g);
        ++LevelOf(part, g.Level).Groups;
    }

    // From the solid handover on all nodes share one LOD sphere. Keep leaf-only cells in their
    // original nodes, but decide a mixed cell once, with all its parts present.
    std::vector<std::vector<Sample>> SharedCells(const std::vector<Node>& nodes, float cell) const {
        std::vector<uint32_t> owner(order.size());
        for (uint32_t i = 0; i < nodes.size(); ++i)
            for (size_t j = nodes[i].from; j < nodes[i].to; ++j) owner[order[j]] = i;
        const auto all = Samples(0, order.size(), cell, true, true);
        std::vector<std::vector<Sample>> byNode(nodes.size());
        for (size_t i = 0; i < all.size();) {
            size_t to = i + 1;
            while (to < all.size() && all[to].cell == all[i].cell) ++to;
            size_t solid = i;
            while (solid < to && loose[partOf[all[solid].triangle]]) ++solid;
            for (; i < to; ++i) byNode[owner[all[solid < to ? solid : i].triangle]].push_back(all[i]);
        }
        return byNode;
    }

    // The node's clusters are replaced by voxels of `cell`: a group of each part, all judged from the node's sphere.
    void Coarsen(Node& node, float cell, uint32_t level, const std::vector<Sample>& samples) {
        struct Filling {
            std::vector<uint32_t>  corners;
            std::vector<glm::vec3> points;
        };
        if (level >= joined) node.sphere = whole;  // (the solid parts change all at once)
        std::vector<uint8_t> closed(parts.size(), 0);
        for (uint32_t part = 0; part < parts.size(); ++part)
            if (!node.clusters[part].empty()) CloseGroup(part, node, cell, level), closed[part] = 1, node.clusters[part].clear();

        std::vector<Filling>      filling(parts.size());
        const auto                flush = [&](uint32_t part) {
            Filling& f = filling[part];
            if (f.corners.empty()) return;
            const uint32_t      made = AddCluster(part, f.corners, Around(f.points, cell), level + levelsBelow[part]);
            ClusterMeshCluster& c    = outs[part].Mesh.Clusters[made];
            c.LodBounds = node.sphere, c.LodError = cell, c.Voxels = 1;
            LevelOf(part, c.Level).MaxError = cell;
            node.clusters[part].push_back(made);
            f = {};
        };
        for (size_t i = 0; i < samples.size();) {
            size_t to = i + 1;
            while (to < samples.size() && samples[to].cell == samples[i].cell) ++to;
            float cover[6]{};
            if (!CoverOf(&samples[i], to - i, cell, cover)) {
                i = to;
                continue;
            }
            const uint32_t       part = MakeVoxel(&samples[i], to - i, cell, cover);
            const LeafVoxelMesh& out  = outs[part];
            glm::vec3            half;
            const uint32_t       takes = LeafVoxels::Cubes() || LeafVoxels::IsBox(out.Covers.back(), half) ? LeafVoxels::kBoxTriangles : 1;
            if (filling[part].corners.size() + 3 * takes > 3 * kClusterMax) flush(part);
            filling[part].corners.insert(filling[part].corners.end(), 3 * takes, static_cast<uint32_t>(parts[part].Vertices->size() + out.Voxels.size() - 1));
            filling[part].points.push_back(out.Voxels.back().Position);
            Hide(&samples[i], to - i, out.Covers.back(), kept);
            i = to;
        }
        for (uint32_t part = 0; part < parts.size(); ++part) {
            flush(part);
            if (closed[part]) outs[part].Mesh.Groups.back().Parents = static_cast<uint32_t>(node.clusters[part].size());
        }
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

    void Gather() {
        for (uint32_t part = 0; part < parts.size(); ++part) {
            const LeafVoxelPart& p = parts[part];
            firstVertex.push_back(static_cast<uint32_t>(vertices.size()));
            loose.push_back(LeafVoxels::Suits(ClusterInputOf(p)) ? 1 : 0);
            vertices.insert(vertices.end(), p.Vertices->begin(), p.Vertices->end());
            for (uint32_t i : *p.Indices) indices.push_back(firstVertex.back() + i);
            partOf.insert(partOf.end(), p.Indices->size() / 3, part);
        }
        levelsBelow.assign(parts.size(), 0);
        crown = loose;
    }

    void Prepare() {
        const size_t           triangles = indices.size() / 3;
        std::vector<glm::vec3> at;
        Box                    box;
        for (const ModelVertex& v : vertices) at.push_back(v.Position);
        for (uint32_t i : indices) box.Add(at[i]);
        corner = box.lo;
        float radius = 0.0f;
        for (uint32_t i : indices) radius = std::max(radius, glm::length(at[i] - box.Centre()));
        whole = glm::vec4(box.Centre(), radius * (1.0f + 1e-5f));

        const Pieces pieces(at, indices.data(), triangles);
        shows.assign(triangles, 1.0f), kept.resize(triangles);
        piece = pieces.of;
        FindOutside(at);
        FindClosed(pieces.radius.size());
        std::vector<uint64_t> key(triangles);
        const glm::vec3       reach = glm::max(box.hi - box.lo, glm::vec3(1e-9f));
        const float           scale = 2097151.0f / std::max(reach.x, std::max(reach.y, reach.z));
        for (uint32_t t = 0; t < triangles; ++t) {
            key[t] = Interleave(glm::uvec3(((At(t, 0) + At(t, 1) + At(t, 2)) / 3.0f - corner) * scale));
        }
        order.resize(triangles);
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return key[a] < key[b]; });
    }

    void FindSide() {
        float  area   = 0.0f;
        size_t leaves = 0;
        for (uint32_t t = 0; t < partOf.size(); ++t)
            if (loose[partOf[t]]) area += 0.5f * glm::length(Across(t)), ++leaves;
        side = std::sqrt(area / static_cast<float>(leaves));  // (as large as a triangle: too small, most often)
        while (CellsAt(side) > static_cast<size_t>(kFewer * static_cast<float>(leaves)) && side < 0.5f * whole.w) side *= 1.25f;
    }

    // A part that simplified has lost what shows by the finest voxels errs more than they do: it is of thin pieces too.
    void FindThin() {
        solids.resize(parts.size());
        bool any = false;
        for (uint32_t part = 0; part < parts.size(); ++part) {
            if (loose[part]) continue;
            solids[part] = ClusterMesh::Build(ClusterInputOf(parts[part]));
            if (KeptAt(solids[part], *parts[part].Vertices, side / kVoxelPixels) < kKeeps) loose[part] = 1, solids[part] = {}, any = true;
        }
        if (any) FindSide();
    }

    // The solid parts' own levels, up to where voxels of the same error are fewer, or lose less.
    void PlaceSolids() {
        const bool any = std::find(loose.begin(), loose.end(), 0) != loose.end();
        float cell = side;
        for (uint32_t level = 1; any && level < kMaxLevels && cell < whole.w && joined == kMaxLevels; ++level, cell *= 2.0f) {
            size_t triangles = 0;
            bool   thins     = false;
            for (uint32_t part = 0; part < parts.size(); ++part) {
                if (loose[part]) continue;
                triangles += TrianglesAt(solids[part], cell / kVoxelPixels);
                thins = thins || KeptAt(solids[part], *parts[part].Vertices, cell / kVoxelPixels) < kKeeps;
            }
            if (thins || LeafVoxels::kBoxTriangles * CellsOfSolidsAlone(cell) < triangles) joined = level;
        }
        for (uint32_t part = 0; part < parts.size(); ++part) {
            if (loose[part]) continue;
            outs[part].Solid = 1;
            outs[part].Mesh = joined == kMaxLevels ? std::move(solids[part]) : UpTo(solids[part], side * std::exp2(static_cast<float>(joined - 1)), whole);
            const uint32_t levels = static_cast<uint32_t>(outs[part].Mesh.Levels.size());
            levelsBelow[part]     = levels > joined ? levels - joined : 0;
        }
    }

    std::vector<Node> FirstNodes() {
        std::vector<Node> nodes;
        const size_t      triangles = order.size();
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
        return nodes;
    }

    std::vector<Node> Join(const std::vector<Node>& nodes) const {
        std::vector<Node> joinedNodes;
        for (size_t i = 0; i < nodes.size(); i += kJoined) {
            const size_t to = std::min(nodes.size(), i + kJoined);
            Node         n;
            n.from = nodes[i].from, n.to = nodes[to - 1].to;
            n.sphere = Enclose(&nodes[i], &nodes[i] + (to - i));
            n.clusters.resize(parts.size());
            for (size_t k = i; k < to; ++k)
                for (size_t part = 0; part < parts.size(); ++part)
                    n.clusters[part].insert(n.clusters[part].end(), nodes[k].clusters[part].begin(), nodes[k].clusters[part].end());
            joinedNodes.push_back(std::move(n));
        }
        return joinedNodes;
    }

    // The coarsest: in a group that became nothing.
    void AddRoots(const std::vector<Node>& nodes) {
        for (const Node& n : nodes)
            for (uint32_t part = 0; part < parts.size(); ++part) {
                if (n.clusters[part].empty()) continue;
                ClusterMesh&     mesh = outs[part].Mesh;
                ClusterMeshGroup root;
                root.LodBounds = n.sphere, root.ParentError = ClusterMesh::kRootError;
                root.Level     = static_cast<uint32_t>(mesh.Levels.size() - 1);
                root.Children  = static_cast<uint32_t>(n.clusters[part].size());
                for (uint32_t c : n.clusters[part]) mesh.Clusters[c].Group = static_cast<uint32_t>(mesh.Groups.size());
                mesh.Groups.push_back(root);
                ++mesh.Levels.back().Groups;
            }
    }

    void Run() {
        Gather();
        outs.resize(parts.size());
        if (std::find(loose.begin(), loose.end(), 1) == loose.end()) {
            for (size_t part = 0; part < parts.size(); ++part) outs[part].Mesh = ClusterMesh::Build(ClusterInputOf(parts[part]));
            return;
        }
        Prepare();
        FindSide();
        FindThin();
        PlaceSolids();
        std::vector<Node> nodes = FirstNodes();
        // (A leaf cluster's own error is nothing, whatever sphere it is judged from.)
        const auto smallest = [&] {
            return nodes.size() == 1 && std::all_of(nodes[0].clusters.begin(), nodes[0].clusters.end(), [](const auto& c) { return c.size() <= 1; });
        };
        float cell = side;
        for (uint32_t level = 1; level < kMaxLevels && cell < whole.w; ++level, cell *= 2.0f) {
            std::fill(kept.begin(), kept.end(), glm::vec2(0.0f));
            if (level >= joined && nodes.size() > 1 && LeafVoxels::GridWood()) {
                const auto shared = SharedCells(nodes, cell);
                for (size_t i = 0; i < nodes.size(); ++i) Coarsen(nodes[i], cell, level, shared[i]);
            } else {
                for (Node& n : nodes) Coarsen(n, cell, level, Samples(n.from, n.to, cell, level >= joined, level >= joined && LeafVoxels::GridWood()));
            }
            for (size_t i = 0; i < kept.size(); ++i)
                if (const glm::vec2& k = kept[i]; k.y > 0.0f) shows[i] *= k.x / k.y;
            if (smallest() && (joined == kMaxLevels || level >= joined)) break;
            nodes = Join(nodes);
        }
        AddRoots(nodes);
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
    static float pixels = kPixels;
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

ClusterMeshInput ClusterInputOf(const LeafVoxelPart& part) {
    ClusterMeshInput in;
    if (part.Vertices->empty()) return in;
    const ModelVertex& v = part.Vertices->front();
    in.Positions = &v.Position.x, in.VertexCount = part.Vertices->size(), in.PositionStride = sizeof(ModelVertex);
    in.Indices = part.Indices->data(), in.IndexCount = part.Indices->size();
    in.Normals = &v.Normal.x, in.NormalStride = sizeof(ModelVertex);
    in.UVs = &v.TexCoord.x, in.UVStride = sizeof(ModelVertex);
    return in;
}

LeafVoxelMesh LeafVoxels::Build(const std::vector<ModelVertex>& vertices, const std::vector<uint32_t>& indices) {
    return std::move(BuildPlant({{&vertices, &indices}})[0]);
}

std::vector<LeafVoxelMesh> LeafVoxels::BuildPlant(const std::vector<LeafVoxelPart>& parts) {
    SE_LOAD_SCOPE("LeafVoxels::BuildPlant");
    std::vector<LeafVoxelMesh> outs(parts.size());
    Hasher                     key;
    const uint32_t             cubes = Cubes(), thins = ThinsWood();
    const uint32_t wood = GridWood();
    key.Add(&cubes, sizeof(cubes)).Add(&thins, sizeof(thins)).Add(&wood, sizeof(wood));
    for (const LeafVoxelPart& p : parts) {
        const uint64_t sizes[2] = {p.Vertices->size(), p.Indices->size()};
        if (sizes[0] < 3 || sizes[1] < 3) return outs;
        key.Add(sizes, sizeof(sizes)).Add(p.Vertices->data(), sizes[0] * sizeof(ModelVertex)).Add(p.Indices->data(), sizes[1] * sizeof(uint32_t));
    }
    if (CacheBlob blob = DiskCache::Open("leafvoxels", kCacheVersion, key.Value())) {
        BlobReader in(blob.Data(), blob.Size());
        for (LeafVoxelMesh& out : outs) in.Vec(out.Mesh.Indices), in.Vec(out.Mesh.Clusters), in.Vec(out.Mesh.Groups), in.Vec(out.Mesh.Levels), in.Vec(out.Voxels), in.Vec(out.Covers), in.Vec(out.From);
        for (LeafVoxelMesh& out : outs) in.Pod(out.Solid);
        if (in.AtEnd()) return outs;
        outs.assign(parts.size(), {});
    }
    Builder{parts, outs}.Run();
    BlobWriter blob;
    for (const LeafVoxelMesh& out : outs)
        blob.Vec(out.Mesh.Indices), blob.Vec(out.Mesh.Clusters), blob.Vec(out.Mesh.Groups), blob.Vec(out.Mesh.Levels), blob.Vec(out.Voxels), blob.Vec(out.Covers), blob.Vec(out.From);
    for (const LeafVoxelMesh& out : outs) blob.Pod(out.Solid);
    DiskCache::Write("leafvoxels", kCacheVersion, key.Value(), blob.bytes.data(), blob.bytes.size());
    return outs;
}

glm::uvec4 LeafVoxels::PackCover(const float (&cover)[6], float side, float together) {
    return {glm::packHalf2x16({cover[0], cover[1]}), glm::packHalf2x16({cover[2], cover[3]}), glm::packHalf2x16({cover[4], cover[5]}), glm::packHalf2x16({side, together})};
}

glm::uvec4 LeafVoxels::PackBox(const glm::vec3& half) {
    return {glm::packHalf2x16({half.x, half.y}), glm::packHalf2x16({half.z, 0.0f}), 0u, glm::packHalf2x16({-1.0f, 0.0f})};
}

bool LeafVoxels::IsBox(const glm::uvec4& cover, glm::vec3& half) {
    half = glm::vec3(glm::unpackHalf2x16(cover.x), glm::unpackHalf2x16(cover.y).x);
    return glm::unpackHalf2x16(cover.w).x < 0.0f;
}

bool LeafVoxels::Cubes() {
    static const bool on = [] {
        const char* v = std::getenv("SE_LEAF_CUBES");
        return v && v[0] == '1';
    }();
    return on;
}

bool LeafVoxels::GridWood() {
    static const bool on = [] {
        const char* v = std::getenv("SE_VOXEL_WOOD");
        return v && v[0] == '1';
    }();
    return on;
}

float LeafVoxels::WoodStep(float cell) {
    return std::ldexp(1.0f, std::max(-24, std::ilogb(cell) - 10));
}

bool LeafVoxels::ThinsWood() {
    static const bool on = [] {
        const char* v = std::getenv("SE_LEAF_THIN_WOOD");
        return !(v && v[0] == '0');
    }();
    return on;
}

int& LeafVoxels::Plain() {
    static int plain = 0;
    return plain;
}

bool& LeafVoxels::Whole() {
    static bool whole = false;
    return whole;
}

// (Seen along v, a cube of side 1 covers |x| + |y| + |z|.)
bool LeafVoxels::IsCube(const glm::uvec4& cover, const glm::vec3& v, float& half) {
    half = 0.5f * Side(cover, v) / std::sqrt(std::abs(v.x) + std::abs(v.y) + std::abs(v.z));
    return glm::unpackHalf2x16(cover.w).y >= kCube;
}

float LeafVoxels::Side(const glm::uvec4& cover, const glm::vec3& v) {
    const glm::vec2 a = glm::unpackHalf2x16(cover.x), b = glm::unpackHalf2x16(cover.y), c = glm::unpackHalf2x16(cover.z);
    const float     across = a.x * v.x * v.x + a.y * v.y * v.y + b.x * v.z * v.z + 2.0f * (b.y * v.x * v.y + c.x * v.x * v.z + c.y * v.y * v.z);
    const float     all = std::sqrt(std::max(across, 0.0f));
    glm::vec2       d   = glm::unpackHalf2x16(cover.w);  // the cell's side, the share of one leaf
    if (d.y >= kCube) d.y -= kCube;
    // One leaf covers its place whole; the others, laid at random, hide some of each other (Beer's law).
    const float full = 1.0f - (1.0f - std::min(d.y * all, 1.0f)) * std::exp((d.y - 1.0f) * all);
    return d.x * std::sqrt(full * (1.0f + kLaidOver * full));
}

}  // namespace se
