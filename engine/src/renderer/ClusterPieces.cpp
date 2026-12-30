#include "engine/renderer/ClusterPieces.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numeric>
#include <unordered_map>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "meshoptimizer.h"

namespace se {

namespace {

constexpr uint32_t kCacheVersion = 1;  // raised when the same input would give other pieces
constexpr uint32_t kClusterMax = ClusterMesh::kMaxTriangles;
constexpr size_t   kGroupSize  = 16;     // clusters simplified together
constexpr uint32_t kMaxLevels  = 24;
constexpr float    kOutline    = 0.15f;  // of a piece's radius: how far its outline may move before pieces go instead
constexpr size_t   kFits       = 4;      // clusters: a piece of up to this many is simplified into one, if its outline allows
constexpr float    kEnough     = 0.6f;   // of a group's triangles: a level that keeps more is not worth its clusters

// What is left of a piece at some level (a piece of more than a cluster's triangles is several, with one middle and number).
struct Piece {
    std::vector<uint32_t> tris;  // into the vertices made
    glm::vec3             middle{0.0f};
    float                 radius = 0.0f;  // as it was at first
    float                 growth = 1.0f;
    uint32_t              number = 0;  // the lowest stay longest
    bool                  part   = false;  // of a larger piece: its outline is shared, so it keeps its triangles
};

uint32_t Scatter(uint32_t x) {
    x *= 0x9e3779b9u;
    x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

uint32_t Spread(uint32_t v) {
    v = (v | (v << 16)) & 0x030000FFu, v = (v | (v << 8)) & 0x0300F00Fu;
    v = (v | (v << 4)) & 0x030C30C3u;
    return (v | (v << 2)) & 0x09249249u;
}

struct Builder {
    const ClusterMeshInput&     in;
    const ClusterPiecesOptions& options;
    ClusterPieces&              out;

    glm::vec4 whole{0.0f};  // round all of the finest level

    struct Cluster {
        uint32_t           id = 0;
        std::vector<Piece> pieces;
    };

    glm::vec3 Input(uint32_t v) const {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const char*>(in.Positions) + v * in.PositionStride);
        return {p[0], p[1], p[2]};
    }

    float Area(const Piece& p) const {
        float area = 0.0f;
        for (size_t i = 0; i + 2 < p.tris.size(); i += 3) {
            const glm::vec3 a = out.Positions[p.tris[i]];
            area += 0.5f * glm::length(glm::cross(out.Positions[p.tris[i + 1]] - a, out.Positions[p.tris[i + 2]] - a));
        }
        return area;
    }

    // The separate pieces: triangles joined by a vertex, or by two in the same place.
    std::vector<Piece> Split() const {
        std::vector<uint32_t> root(in.VertexCount);
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](uint32_t v) {
            while (root[v] != v) root[v] = root[root[v]], v = root[v];
            return v;
        };
        const auto join = [&](uint32_t a, uint32_t b) {
            a = find(a), b = find(b);
            if (a != b) root[std::max(a, b)] = std::min(a, b);
        };
        std::vector<uint32_t> byPlace(in.VertexCount);
        std::iota(byPlace.begin(), byPlace.end(), 0u);
        const auto before = [&](uint32_t a, uint32_t b) {
            const glm::vec3 p = Input(a), q = Input(b);
            return p.x != q.x ? p.x < q.x : p.y != q.y ? p.y < q.y : p.z < q.z;
        };
        std::sort(byPlace.begin(), byPlace.end(), before);
        for (size_t i = 1; i < byPlace.size(); ++i)
            if (Input(byPlace[i - 1]) == Input(byPlace[i])) join(byPlace[i - 1], byPlace[i]);
        const size_t corners = in.IndexCount - in.IndexCount % 3;
        for (size_t t = 0; t < corners; t += 3) join(in.Indices[t], in.Indices[t + 1]), join(in.Indices[t], in.Indices[t + 2]);

        std::unordered_map<uint32_t, size_t> at;
        std::vector<Piece>                   whole;
        for (size_t t = 0; t < corners; t += 3) {
            const uint32_t r          = find(in.Indices[t]);
            const auto [it, isNew] = at.emplace(r, whole.size());
            if (isNew) whole.emplace_back(), whole.back().number = Scatter(r);
            std::vector<uint32_t>& tris = whole[it->second].tris;
            tris.insert(tris.end(), in.Indices + t, in.Indices + t + 3);
        }
        std::vector<Piece> pieces;
        for (Piece& p : whole) {
            for (uint32_t v : p.tris) p.middle += Input(v) / static_cast<float>(p.tris.size());
            for (uint32_t v : p.tris) p.radius = std::max(p.radius, glm::length(Input(v) - p.middle));
            // (A piece in parts keeps its triangles at every level: one a little over a cluster loses some first.)
            for (size_t before = p.tris.size() + 1; p.tris.size() > 3 * kClusterMax && p.tris.size() <= kFits * 3 * kClusterMax && p.tris.size() < before;) {
                before = p.tris.size();
                Coarsen(p);
            }
            if (p.tris.size() <= 3 * kClusterMax) {
                pieces.push_back(std::move(p));
                continue;
            }
            for (size_t from = 0; from < p.tris.size(); from += 3 * kClusterMax) {
                Piece part = p;
                part.part  = true;
                part.tris.assign(p.tris.begin() + from, p.tris.begin() + std::min(p.tris.size(), from + 3 * kClusterMax));
                pieces.push_back(std::move(part));
            }
        }
        return pieces;
    }

    // Neighbours next to each other in the list.
    static void Order(std::vector<Piece>& pieces) {
        glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
        for (const Piece& p : pieces) lo = glm::min(lo, p.middle), hi = glm::max(hi, p.middle);
        const glm::vec3 scale = 1023.0f / glm::max(hi - lo, glm::vec3(1e-9f));
        const auto      key   = [&](const Piece& p) {
            const glm::uvec3 c((p.middle - lo) * scale);
            return Spread(c.x) | Spread(c.y) << 1 | Spread(c.z) << 2;
        };
        std::stable_sort(pieces.begin(), pieces.end(), [&](const Piece& a, const Piece& b) { return key(a) < key(b); });
    }

    glm::vec4 SphereAround(const std::vector<Piece>& pieces) const {
        glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
        for (const Piece& p : pieces)
            for (uint32_t v : p.tris) lo = glm::min(lo, out.Positions[v]), hi = glm::max(hi, out.Positions[v]);
        const glm::vec3 centre = 0.5f * (lo + hi);
        float           radius = 0.0f;
        for (const Piece& p : pieces)
            for (uint32_t v : p.tris) radius = std::max(radius, glm::length(out.Positions[v] - centre));
        return glm::vec4(centre, radius);
    }

    // Clusters of whole pieces, in the order given.
    std::vector<Cluster> Pack(std::vector<Piece> pieces, uint32_t level) {
        std::vector<Cluster> clusters;
        size_t               corners = 0;
        for (Piece& p : pieces) {
            if (clusters.empty() || corners + p.tris.size() > 3 * kClusterMax) clusters.emplace_back(), corners = 0;
            corners += p.tris.size();
            clusters.back().pieces.push_back(std::move(p));
        }
        for (Cluster& c : clusters) {
            ClusterMeshCluster made;
            made.FirstIndex = static_cast<uint32_t>(out.Mesh.Indices.size());
            for (const Piece& p : c.pieces) out.Mesh.Indices.insert(out.Mesh.Indices.end(), p.tris.begin(), p.tris.end());
            made.TriangleCount = static_cast<uint32_t>((out.Mesh.Indices.size() - made.FirstIndex) / 3);
            made.Level         = level;
            made.Bounds = made.LodBounds = SphereAround(c.pieces);
            c.id                         = static_cast<uint32_t>(out.Mesh.Clusters.size());
            out.Mesh.Clusters.push_back(made);
        }
        return clusters;
    }

    // The piece with about half its triangles, if its outline allows. Returns how far it strayed.
    float Coarsen(Piece& p) const {
        if (p.part || p.tris.size() <= 6) return 0.0f;
        std::vector<uint32_t>  global, local;
        std::vector<glm::vec3> places;
        for (uint32_t v : p.tris) {
            // (Vertices in one place count as one: a leaf's sheet has a seam where its texture is cut.)
            size_t k = 0;
            while (k < global.size() && global[k] != v) ++k;
            if (k == global.size()) global.push_back(v), places.push_back(out.Positions[v]);
            local.push_back(static_cast<uint32_t>(k));
        }
        std::vector<uint32_t> fewer(local.size());
        float                 error = 0.0f;
        const size_t          target = std::max<size_t>(p.tris.size() / 6 * 3, 6);
        const size_t          count  = meshopt_simplify(fewer.data(), local.data(), local.size(), &places[0].x, places.size(), sizeof(glm::vec3), target,
                                                        kOutline * p.radius * p.growth, meshopt_SimplifyErrorAbsolute, &error);
        if (count < 3 || count >= p.tris.size()) return 0.0f;
        p.tris.resize(count);
        for (size_t i = 0; i < count; ++i) p.tris[i] = global[fewer[i]];
        return error;
    }

    void Grow(Piece& p, float by) {
        by = std::min(by, options.MaxGrowth / p.growth);
        if (by <= 1.0f) return;
        std::unordered_map<uint32_t, uint32_t> moved;
        for (uint32_t& v : p.tris) {
            const auto [it, isNew] = moved.emplace(v, static_cast<uint32_t>(out.Positions.size()));
            if (isNew) {
                const glm::vec3 grown = p.middle + (out.Positions[v] - p.middle) * by;
                const uint32_t  from  = out.Source[v];
                out.Positions.push_back(grown), out.Source.push_back(from);
            }
            v = it->second;
        }
        p.growth *= by;
    }

    static size_t Corners(const std::vector<Piece>& pieces) {
        size_t n = 0;
        for (const Piece& p : pieces) n += p.tris.size();
        return n;
    }

    // The finest level within options.MostTriangles: every piece simplified as far as its outline allows, and only if
    // that is not enough some of them left out.
    void Fit(std::vector<Piece>& pieces) {
        const size_t most = 3 * options.MostTriangles;
        if (most == 0 || Corners(pieces) <= most) return;
        float covered = 0.0f;
        for (const Piece& p : pieces) covered += Area(p);
        for (size_t before = Corners(pieces) + 1; Corners(pieces) > most && Corners(pieces) < before;) {
            before = Corners(pieces);
            for (Piece& p : pieces) Coarsen(p);
        }
        if (Corners(pieces) > most) Drop(pieces, covered, most);
        // (A curled leaf cut to a few triangles covers less.)
        float left = 0.0f;
        for (const Piece& p : pieces) left += Area(p);
        const float by = std::sqrt(covered / std::max(left, 1e-20f));
        if (by > 1.001f)
            for (Piece& p : pieces) Grow(p, by);
    }

    // Brings a group's pieces to about half their triangles; the error is how far a piece's edge has moved.
    float Reduce(std::vector<Piece>& pieces, float covered) {
        const size_t before = Corners(pieces);
        float        error  = 0.0f;
        for (Piece& p : pieces) error = std::max(error, Coarsen(p));
        if (static_cast<float>(Corners(pieces)) <= kEnough * static_cast<float>(before)) return error;
        return std::max(error, Drop(pieces, covered, before / 2));
    }

    // Leaves out pieces until `most` corners are left, and grows the others to cover what all of them did.
    float Drop(std::vector<Piece>& pieces, float covered, size_t most) {
        float               error = 0.0f;
        std::vector<size_t> order(pieces.size());
        std::iota(order.begin(), order.end(), size_t(0));
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return pieces[a].number < pieces[b].number; });
        std::vector<uint8_t> stays(pieces.size(), 0);
        size_t               corners = 0;
        float                kept = 0.0f;
        for (size_t i = 0; i < order.size(); ++i) {
            const Piece& p = pieces[order[i]];
            if (i > 0 && p.number != pieces[order[i - 1]].number && corners + p.tris.size() > most) break;
            stays[order[i]] = 1, corners += p.tris.size(), kept += Area(p);
        }
        const float        by = std::sqrt(std::max(covered / std::max(kept, 1e-20f), 1.0f));
        std::vector<Piece> left;
        // (Judged by what most of the cover is made of: by the largest piece, one long twig held a whole crown at its finest.)
        for (size_t i = 0; i < pieces.size(); ++i) {
            if (!stays[i]) continue;
            error += pieces[i].radius * (pieces[i].growth * by - 1.0f) * Area(pieces[i]) / std::max(kept, 1e-20f);
            Grow(pieces[i], by);
            left.push_back(std::move(pieces[i]));
        }
        pieces = std::move(left);
        return error;
    }

    ClusterMeshGroup GroupOf(const std::vector<Cluster>& level, size_t from, size_t to, uint32_t depth) const {
        ClusterMeshGroup group;
        group.Level    = depth;
        group.Children = static_cast<uint32_t>(to - from);
        glm::vec3 centre(0.0f);
        for (size_t i = from; i < to; ++i) centre += glm::vec3(out.Mesh.Clusters[level[i].id].LodBounds) / static_cast<float>(to - from);
        float radius = 0.0f;
        for (size_t i = from; i < to; ++i) {
            const ClusterMeshCluster& c = out.Mesh.Clusters[level[i].id];
            radius                      = std::max(radius, glm::length(glm::vec3(c.LodBounds) - centre) + c.LodBounds.w);
            group.ParentError           = std::max(group.ParentError, c.LodError);
        }
        group.LodBounds = glm::vec4(centre, radius * (1.0f + 1e-5f));  // (never under a child's by rounding)
        // Spheres round spheres soon reach far past the plant, which then counts as much nearer than it is: no group's
        // needs to be more than the one round all of the finest level.
        if (glm::length(centre - glm::vec3(whole)) + group.LodBounds.w > whole.w) group.LodBounds = whole;
        return group;
    }

    void Tell(const std::vector<Cluster>& level) {
        ClusterMeshLevel told;
        for (const Cluster& c : level) {
            const ClusterMeshCluster& made = out.Mesh.Clusters[c.id];
            told.Clusters++, told.Triangles += made.TriangleCount;
            told.MaxError = std::max(told.MaxError, made.LodError);
        }
        out.Mesh.Levels.push_back(told);
    }

    // The clusters of a group simplified: the group's error is theirs, judged from the group's sphere.
    void Simplify(std::vector<Cluster>& level, size_t from, size_t to, uint32_t depth, std::vector<Cluster>& next) {
        ClusterMeshGroup   group = GroupOf(level, from, to, depth);
        std::vector<Piece> pieces;
        for (size_t i = from; i < to; ++i) {
            out.Mesh.Clusters[level[i].id].Group = static_cast<uint32_t>(out.Mesh.Groups.size());
            for (Piece& p : level[i].pieces) pieces.push_back(std::move(p));
        }
        float covered = 0.0f;
        for (const Piece& p : pieces) covered += Area(p);
        group.ParentError         = std::max(group.ParentError, options.ErrorScale * Reduce(pieces, covered));
        std::vector<Cluster> made = Pack(std::move(pieces), depth + 1);
        for (Cluster& c : made) {
            out.Mesh.Clusters[c.id].LodBounds = group.LodBounds;
            out.Mesh.Clusters[c.id].LodError  = group.ParentError;
            next.push_back(std::move(c));
        }
        group.Parents = static_cast<uint32_t>(made.size());
        out.Mesh.Groups.push_back(group);
        out.Mesh.Levels.back().Groups++;
    }

    // The vertices no triangle is left with go.
    void Compact() {
        constexpr uint32_t     kNone = 0xFFFFFFFFu;
        std::vector<uint32_t>  place(out.Positions.size(), kNone), source;
        std::vector<glm::vec3> positions;
        for (uint32_t& i : out.Mesh.Indices) {
            uint32_t& at = place[i];
            if (at == kNone) at = static_cast<uint32_t>(source.size()), source.push_back(out.Source[i]), positions.push_back(out.Positions[i]);
            i = at;
        }
        out.Source = std::move(source), out.Positions = std::move(positions);
    }

    void Run() {
        out.Source.resize(in.VertexCount);
        std::iota(out.Source.begin(), out.Source.end(), 0u);
        for (uint32_t v : out.Source) out.Positions.push_back(Input(v));
        std::vector<Piece> pieces = Split();
        Fit(pieces);
        Order(pieces);
        whole = SphereAround(pieces);
        std::vector<Cluster> level = Pack(std::move(pieces), 0);
        Tell(level);
        // (A finest cluster's own error is nothing, whatever sphere it is judged from.)
        for (const Cluster& c : level)
            if (glm::vec4& s = out.Mesh.Clusters[c.id].LodBounds; glm::length(glm::vec3(s - whole)) + s.w > whole.w) s = whole;
        for (uint32_t depth = 0; level.size() > 1 && depth + 1 < kMaxLevels; ++depth) {
            std::vector<Cluster> next;
            for (size_t from = 0; from < level.size(); from += kGroupSize) Simplify(level, from, std::min(level.size(), from + kGroupSize), depth, next);
            level = std::move(next);
            Tell(level);
        }
        // The last level in a group of its own, never simplified.
        ClusterMeshGroup root = GroupOf(level, 0, level.size(), static_cast<uint32_t>(out.Mesh.Levels.size() - 1));
        root.ParentError      = ClusterMesh::kRootError;
        for (const Cluster& c : level) out.Mesh.Clusters[c.id].Group = static_cast<uint32_t>(out.Mesh.Groups.size());
        out.Mesh.Groups.push_back(root);
        out.Mesh.Levels.back().Groups++;
        Compact();
    }
};

uint64_t KeyOf(const ClusterMeshInput& input, const ClusterPiecesOptions& options) {
    Hasher key;
    key.Pod(options.MaxGrowth).Pod(options.ErrorScale).Pod(options.MostTriangles).Pod(input.VertexCount).Pod(input.IndexCount).Pod(input.PositionStride);
    key.Add(input.Positions, (input.VertexCount - 1) * input.PositionStride + 3 * sizeof(float));
    return key.Add(input.Indices, input.IndexCount * sizeof(uint32_t)).Value();
}

bool ReadKept(uint64_t key, ClusterPieces& out) {
    const CacheBlob blob = DiskCache::Open("clusterpieces", kCacheVersion, key);
    if (!blob) return false;
    BlobReader in(blob.Data(), blob.Size());
    in.Vec(out.Mesh.Indices), in.Vec(out.Mesh.Clusters), in.Vec(out.Mesh.Groups), in.Vec(out.Mesh.Levels), in.Vec(out.Source), in.Vec(out.Positions);
    if (in.AtEnd()) return DiskCache::Tally(blob.Data(), blob.Size()), true;
    out = {};
    return false;
}

void Keep(uint64_t key, const ClusterPieces& made) {
    BlobWriter out;
    out.Vec(made.Mesh.Indices), out.Vec(made.Mesh.Clusters), out.Vec(made.Mesh.Groups), out.Vec(made.Mesh.Levels), out.Vec(made.Source), out.Vec(made.Positions);
    DiskCache::Tally(out.bytes.data(), out.bytes.size());
    DiskCache::Write("clusterpieces", kCacheVersion, key, out.bytes.data(), out.bytes.size());
}

}  // namespace

ClusterPieces ClusterPieces::Build(const ClusterMeshInput& input, const ClusterPiecesOptions& options) {
    SE_LOAD_SCOPE("ClusterPieces::Build");
    ClusterPieces out;
    if (!input.Positions || !input.Indices || input.VertexCount < 3 || input.IndexCount < 3) return out;
    const uint64_t key = KeyOf(input, options);
    if (ReadKept(key, out)) return out;
    Builder{input, options, out}.Run();
    Keep(key, out);
    return out;
}

}  // namespace se
