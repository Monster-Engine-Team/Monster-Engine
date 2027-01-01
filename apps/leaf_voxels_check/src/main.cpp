// Checks LeafVoxels on a model's crowns, on the CPU: the levels fit together, and from any side a level covers
// as much of the picture as the leaves it stands for. Beside it, what the ordinary cluster levels cover.
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <tuple>
#include <vector>

#include <glm.hpp>
#include <gtc/matrix_transform.hpp>

#include "engine/renderer/ClusterCuts.h"
#include "engine/renderer/LeafVoxels.h"
#include "engine/renderer/VoxelRecord.h"
#include "engine/resources/AssimpModelLoader.h"
#include "engine/resources/ModelData.h"

namespace {

int failed = 0;
void Check(bool ok, const char* what) {
    if (!ok) ++failed;
    std::printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

// A picture seen along `forward` without perspective; what is drawn covers it or not, `kFine` samples across a pixel, and
// the nearest hides the rest.
struct Picture {
    static constexpr int kFine = 4;
    glm::vec3            forward, right, up;
    glm::vec2            lo;
    float                step;
    int                  width, height;
    std::vector<uint8_t> covered;
    std::vector<float>   depth;
    std::vector<uint8_t> shown;       // which part is seen there
    uint8_t              part = 0;  // ... that is being drawn

    Picture(const glm::vec3& along, const glm::vec4& sphere, float pixel) : forward(glm::normalize(along)), step(pixel / kFine) {
        right = glm::normalize(glm::cross(forward, std::abs(forward.y) > 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0)));
        up    = glm::cross(right, forward);
        lo    = glm::vec2(glm::dot(glm::vec3(sphere), right), glm::dot(glm::vec3(sphere), up)) - sphere.w;
        width = height = static_cast<int>(2.0f * sphere.w / pixel + 1.0f) * kFine;
        covered.assign(static_cast<size_t>(width) * height, 0);
        depth.assign(covered.size(), std::numeric_limits<float>::max()), shown.assign(covered.size(), 0);
    }
    glm::vec3 At(const glm::vec3& p) const { return {(glm::vec2(glm::dot(p, right), glm::dot(p, up)) - lo) / step, glm::dot(p, forward)}; }
    void      Draw(glm::vec3 a, glm::vec3 b, glm::vec3 c) {
        const auto cross = [](const auto& u, const auto& v) { return u.x * v.y - u.y * v.x; };
        if (cross(b - a, c - a) < 0.0f) std::swap(b, c);
        const float     twice = cross(b - a, c - a);
        if (twice <= 0.0f) return;
        const glm::vec2 from = glm::max(glm::floor(glm::vec2(glm::min(a, glm::min(b, c))) - 0.5f), 0.0f);
        const glm::vec2 to   = glm::min(glm::ceil(glm::vec2(glm::max(a, glm::max(b, c))) - 0.5f), glm::vec2(width - 1, height - 1));
        for (int y = static_cast<int>(from.y); y <= static_cast<int>(to.y); ++y)
            for (int x = static_cast<int>(from.x); x <= static_cast<int>(to.x); ++x) {
                const glm::vec2 p(x + 0.5f, y + 0.5f);
                const float     ofC = cross(b - a, p - glm::vec2(a)), ofA = cross(c - b, p - glm::vec2(b)), ofB = cross(a - c, p - glm::vec2(c));
                if (ofA < 0.0f || ofB < 0.0f || ofC < 0.0f) continue;
                const size_t at  = static_cast<size_t>(y) * width + x;
                const float  away = (ofA * a.z + ofB * b.z + ofC * c.z) / twice;
                covered[at]      = 1;
                if (away < depth[at]) depth[at] = away, shown[at] = part;
            }
    }
    double Covered() const {
        size_t n = 0;
        for (uint8_t c : covered) n += c;
        return static_cast<double>(n);
    }
    // Of what is covered, the share where this part is seen.
    double Shown(uint8_t which) const {
        size_t n = 0;
        for (size_t i = 0; i < covered.size(); ++i) n += covered[i] && shown[i] == which;
        return static_cast<double>(n) / std::max(Covered(), 1.0);
    }
    // The share this leaves open of what the other covers further than a pixel and a half from its edge.
    double Holes(const Picture& o, size_t* interior = nullptr, int kEdge = kFine * 3 / 2) const {
        size_t        open = 0, all = 0;
        for (int y = kEdge; y < height - kEdge; ++y)
            for (int x = kEdge; x < width - kEdge; ++x) {
                const auto at     = [&](int u, int v) { return static_cast<size_t>(v) * width + u; };
                bool       within = o.covered[at(x, y)] != 0;
                for (int k = 1; k <= kEdge && within; ++k) within = o.covered[at(x + k, y)] && o.covered[at(x - k, y)] && o.covered[at(x, y + k)] && o.covered[at(x, y - k)];
                all += within, open += within && !covered[at(x, y)];
            }
        if (interior) *interior = all;
        return all > (interior ? 0u : 200u) ? static_cast<double>(open) / static_cast<double>(all) : 0.0;
    }
    // How far the shares covered in squares of `pixels` pixels are apart, of the mean share where there is anything.
    double Apart(const Picture& o, int pixels) const {
        const int across = kFine * pixels;
        double    apart = 0.0, sum = 0.0;
        for (int y = 0; y < height; y += across)
            for (int x = 0; x < width; x += across) {
                int mine = 0, others = 0;
                for (int v = y; v < std::min(y + across, height); ++v)
                    for (int u = x; u < std::min(x + across, width); ++u) mine += covered[static_cast<size_t>(v) * width + u], others += o.covered[static_cast<size_t>(v) * width + u];
                apart += std::abs(mine - others), sum += others;
            }
        return apart / std::max(sum, 1.0);
    }
};

struct Crown {
    const std::vector<se::ModelVertex>& vertices;
    const std::vector<uint32_t>&        indices;
    se::LeafVoxelMesh                   voxels;
    se::ClusterMesh                     plain;

    glm::vec3 At(uint32_t v) const { return vertices[v].Position; }

    void DrawVoxel(Picture& p, uint32_t number) const {
        glm::vec3 half;
        float     cube = 0.0f;
        bool      box  = se::LeafVoxels::IsBox(voxels.Covers[number], half);
        if (!box && se::LeafVoxels::IsCube(voxels.Covers[number], p.forward, cube)) box = true, half = glm::vec3(cube);
        if (box) {
            for (int face = 0; face < 3; ++face) {
                glm::vec3 centre = voxels.Voxels[number].Position, u(0.0f), v(0.0f);
                centre[face] += p.forward[face] > 0.0f ? -half[face] : half[face];
                u[(face + 1) % 3] = half[(face + 1) % 3], v[(face + 2) % 3] = half[(face + 2) % 3];
                p.Draw(p.At(centre - u - v), p.At(centre + u - v), p.At(centre + u + v)), p.Draw(p.At(centre - u - v), p.At(centre + u + v), p.At(centre - u + v));
            }
            return;
        }
        constexpr float kOut = 0.8773826753f;  // from its middle to a corner, of a triangle as large as a square of side 1
        const float     out  = kOut * se::LeafVoxels::Side(voxels.Covers[number], p.forward) / p.step;
        const glm::vec3 c    = p.At(voxels.Voxels[number].Position);
        p.Draw(c + out * glm::vec3(0.0f, 1.0f, 0.0f), c + out * glm::vec3(-0.8660254f, -0.5f, 0.0f), c + out * glm::vec3(0.8660254f, -0.5f, 0.0f));
    }
    void Draw(Picture& p, const se::ClusterMesh& mesh, uint32_t cluster) const {
        const se::ClusterMeshCluster& c = mesh.Clusters[cluster];
        for (uint32_t i = c.FirstIndex; i < c.FirstIndex + 3 * c.TriangleCount; i += 3) {
            // (A box is there once for each of its triangles.)
            if (c.Voxels && i > c.FirstIndex && mesh.Indices[i] == mesh.Indices[i - 1]) continue;
            if (c.Voxels) DrawVoxel(p, mesh.Indices[i] - static_cast<uint32_t>(vertices.size()));
            else p.Draw(p.At(At(mesh.Indices[i])), p.At(At(mesh.Indices[i + 1])), p.At(At(mesh.Indices[i + 2])));
        }
    }
};

void CheckGraph(const Crown& crown) {
    const se::ClusterMesh& mesh = crown.voxels.Mesh;
    bool                   grows = true, encloses = true, kinds = true;
    uint32_t               leaves = 0;
    for (const se::ClusterMeshCluster& c : mesh.Clusters) {
        const se::ClusterMeshGroup& g = mesh.Groups[c.Group];
        grows    = grows && g.ParentError > c.LodError;
        encloses = encloses && (c.Level == 0 || glm::length(glm::vec3(g.LodBounds - c.LodBounds)) + c.LodBounds.w <= g.LodBounds.w * 1.001f);
        kinds    = kinds && (c.Voxels != 0) == (c.Level > 0);
        if (c.Level == 0) leaves += c.TriangleCount;
    }
    Check(grows, "each level's error is larger than the one below");
    Check(encloses, "each group's sphere holds its clusters'");
    Check(kinds, "level 0 alone is of triangles");
    Check(leaves == crown.indices.size() / 3, "level 0 has every triangle");
}

// Seen from `away`, whether every place is drawn at one level: the triangles whose voxels are drawn counted once.
void CheckCut(const Crown& crown, float away, float fov, float height) {
    const glm::vec4 all   = crown.voxels.Mesh.Groups.back().LodBounds;
    const glm::mat4 view  = glm::lookAt(glm::vec3(all) + glm::vec3(0, 0, all.w + away), glm::vec3(all), glm::vec3(0, 1, 0));
    const float     scale = se::ClusterMesh::LodScale(fov, height);
    uint32_t        n[2]  = {};
    const auto      ours = crown.voxels.Mesh.Cut(view, scale, 0.1f, &n[0]), plain = crown.plain.Cut(view, scale, 0.1f, &n[1]);
    std::printf("  %5.0f m: %7u leaves and voxels in %4zu clusters; ordinary levels %7u in %4zu\n", away, n[0], ours.size(), n[1], plain.size());
}

void CheckCover(const Crown& crown, uint32_t level) {
    const se::ClusterMesh& mesh = crown.voxels.Mesh;
    const float            cell = mesh.Levels[level].MaxError;
    const glm::vec3        sides[] = {{1, 0, 0}, {0, 0, 1}, {0.6f, -0.3f, 0.7f}, {0, -1, 0.01f}};
    std::printf("  level %u, cells of %.3f m, %u voxels: covered of what the leaves do (apart in squares of 4 pixels)\n", level, cell, mesh.Levels[level].Triangles);
    for (const glm::vec3& side : sides) {
        const glm::vec4 all = mesh.Groups.back().LodBounds;
        Picture         truth(side, all, cell), ours(side, all, cell), plain(side, all, cell);
        for (uint32_t c = 0; c < mesh.Clusters.size(); ++c) {
            if (mesh.Clusters[c].Level == 0) crown.Draw(truth, mesh, c);
            if (mesh.Clusters[c].Level == level) crown.Draw(ours, mesh, c);
        }
        for (uint32_t c = 0; c < crown.plain.Clusters.size(); ++c)
            if (crown.plain.Clusters[c].LodError <= cell && crown.plain.Groups[crown.plain.Clusters[c].Group].ParentError > cell) crown.Draw(plain, crown.plain, c);
        const double all4 = truth.Covered();
        std::printf("    along %5.2f %5.2f %5.2f: voxels %6.1f %% (%4.1f %%), ordinary levels %6.1f %% (%4.1f %%)\n", side.x, side.y, side.z, 100.0 * ours.Covered() / all4,
                    100.0 * ours.Apart(truth, 4), 100.0 * plain.Covered() / all4, 100.0 * plain.Apart(truth, 4));
        if (level <= 3) Check(std::abs(ours.Covered() / all4 - 1.0) < 0.1, "within a tenth of the leaves' cover");
    }
}

// A cluster's triangles, or voxels (a box is there once for each of its triangles).
size_t Things(const se::ClusterMesh& mesh, const se::ClusterMeshCluster& c) {
    size_t n = c.Voxels ? 1 : c.TriangleCount;
    for (uint32_t i = c.FirstIndex + 3; c.Voxels && i < c.FirstIndex + 3 * c.TriangleCount; i += 3) n += mesh.Indices[i] != mesh.Indices[i - 1];
    return n;
}

// Whether a cluster is drawn where voxels of `cell` are. (As the renderer judges with voxels of four pixels: a triangle's
// error against a quarter of the cell.)
bool DrawnAt(const se::ClusterMesh& mesh, const se::ClusterMeshCluster& c, float cell) {
    const se::ClusterMeshGroup& g   = mesh.Groups[c.Group];
    const float                 own = c.Voxels ? c.LodError : 4.0f * c.LodError, next = g.ParentVoxels ? g.ParentError : 4.0f * g.ParentError;
    return own <= cell * 1.001f && next > cell * 1.001f;
}

// Whether some triangles and some voxels of the mesh are drawn at once where an error of `shows` covers a pixel: the
// renderer's rule (cluster_select.comp) with every sphere at one depth. `voxelError`: how many times a triangle's error
// a voxel may cover; `coarser`: how many times coarser the triangles are chosen.
bool DrawnTogether(const se::ClusterMesh& mesh, float shows, float voxelError, float coarser) {
    bool triangles = false, voxels = false;
    for (const se::ClusterMeshCluster& c : mesh.Clusters) {
        const se::ClusterMeshGroup& g    = mesh.Groups[c.Group];
        const float                 own  = c.Voxels ? c.LodError / voxelError : c.LodError / coarser;
        const float                 next = g.ParentVoxels ? g.ParentError / voxelError : g.ParentError / coarser;
        if (own <= shows && next > shows) (c.Voxels ? voxels : triangles) = true;
    }
    return triangles && voxels;
}

// A part's triangles have given way where its voxels are drawn, however large a voxel may be (LeafVoxels::TriangleError).
void CheckHandOver(const std::vector<se::LeafVoxelMesh>& plant) {
    int together = 0, without = 0;
    for (const float voxelError : {1.0f, 2.0f, 4.0f, 6.0f, 16.0f, 64.0f}) {
        for (const se::LeafVoxelMesh& part : plant) {
            float least = std::numeric_limits<float>::max(), most = 0.0f;
            for (const se::ClusterMeshCluster& c : part.Mesh.Clusters)
                if (c.LodError > 0.0f) least = std::min(least, c.LodError), most = std::max(most, c.LodError);
            for (float shows = least / 128.0f; shows < 4.0f * most; shows *= 1.02f) {
                together += DrawnTogether(part.Mesh, shows, voxelError, se::LeafVoxels::TriangleError(voxelError));
                without  += DrawnTogether(part.Mesh, shows, voxelError, 1.0f);
            }
        }
    }
    std::printf("    triangles and voxels of a part drawn together: at %d sizes (%d with triangles chosen as other meshes' are)\n", together, without);
    Check(together == 0, "a part's triangles have given way where its voxels are drawn, whatever a voxel's size");
}

// Of what is seen of the plant, how much is of each part: bark and leaves differ in colour.
// Returns by how much the share of a part is off at most.
double CheckShown(const std::vector<Crown>& drawn, const glm::vec4& all, float cell) {
    const glm::vec3     sides[5] = {{0.6f, -0.3f, 0.7f}, {1, 0, 0}, {0, 0, 1}, {-0.5f, -0.1f, 0.8f}, {0.7f, -0.6f, -0.4f}};
    std::vector<double> truly(drawn.size()), shown(drawn.size());
    for (const glm::vec3& side : sides) {
        Picture truth(side, all, cell), ours = truth;
        for (size_t i = 0; i < drawn.size(); ++i) {
            const se::ClusterMesh& mesh = drawn[i].voxels.Mesh;
            truth.part = ours.part = static_cast<uint8_t>(i);
            for (uint32_t c = 0; c < mesh.Clusters.size(); ++c) {
                if (mesh.Clusters[c].Level == 0) drawn[i].Draw(truth, mesh, c);
                if (DrawnAt(mesh, mesh.Clusters[c], cell)) drawn[i].Draw(ours, mesh, c);
            }
        }
        for (size_t i = 0; i < drawn.size(); ++i) truly[i] += truth.Shown(static_cast<uint8_t>(i)) / std::size(sides), shown[i] += ours.Shown(static_cast<uint8_t>(i)) / std::size(sides);
    }
    std::printf("    seen of each part, the plant's own and here:");
    double worst = 0.0;
    for (size_t i = 0; i < drawn.size(); ++i) std::printf("  %.1f %% %.1f %%", 100.0 * truly[i], 100.0 * shown[i]), worst = std::max(worst, std::abs(shown[i] - truly[i]));
    std::printf("\n");
    return worst;
}

// What fills the light's voxels (ClusterCuts) for a copy half as large: covers what the plant does, with fewer clusters the coarser.
void CheckCuts(const std::vector<Crown>& drawn, const glm::vec4& all, float finest) {
    constexpr float kScale = 0.5f;
    size_t          before = SIZE_MAX;
    bool            fewer = true, covers = true;
    for (float cell = finest; cell < 0.2f * all.w; cell *= 2.0f) {
        Picture truth({0.6f, -0.3f, 0.7f}, all, cell), ours = truth;
        size_t  number = 0;
        for (const Crown& part : drawn) {
            const se::ClusterMesh& mesh = part.voxels.Mesh;
            for (uint32_t c = 0; c < mesh.Clusters.size(); ++c)
                if (mesh.Clusters[c].Level == 0) part.Draw(truth, mesh, c);
            se::ClusterCuts cuts;
            const auto&     cut = cuts.Of(0, static_cast<uint32_t>(mesh.Clusters.size()), kScale, {kScale * cell, 0.25f * kScale * cell}, [&](uint32_t k) {
                const se::ClusterMeshCluster& c = mesh.Clusters[k];
                const se::ClusterMeshGroup&   g = mesh.Groups[c.Group];
                return glm::vec2(c.Voxels ? -c.LodError : c.LodError, g.ParentVoxels ? -g.ParentError : g.ParentError);
            });
            for (const uint32_t k : cut) part.Draw(ours, mesh, k);
            number += cut.size();
        }
        covers = covers && std::abs(ours.Covered() / truth.Covered() - 1.0) < 0.1;
        fewer  = fewer && number <= before;
        before = number;
    }
    Check(covers, "the clusters for the light's voxels cover within a tenth of the plant");
    Check(fewer, "and are fewer the coarser");
}

// Distinct occupied cells and containment together rule out any positive volume intersection.
// Check decoded records, since rounding a centre independently of its half lengths can break containment.
void CheckWood(const std::vector<se::LeafVoxelPart>& parts, const std::vector<se::LeafVoxelMesh>& plant) {
    glm::vec3 corner(std::numeric_limits<float>::max());
    for (const auto& p : parts)
        for (uint32_t i : *p.Indices) corner = glm::min(corner, (*p.Vertices)[i].Position);
    std::set<std::tuple<float, int, int, int>> occupied;
    size_t singles = 0, outside = 0, repeated = 0, triangles = 0;
    for (size_t part = 0; part < plant.size(); ++part) {
        const auto& made = plant[part];
        if (!made.Solid) continue;
        for (const auto& c : made.Mesh.Clusters) {
            if (!c.Voxels) continue;
            triangles += c.TriangleCount;
            for (uint32_t i = c.FirstIndex; i < c.FirstIndex + c.TriangleCount * 3; i += 3) {
                if (i != c.FirstIndex && made.Mesh.Indices[i] == made.Mesh.Indices[i - 1]) continue;
                const size_t index = made.Mesh.Indices[i] - parts[part].Vertices->size();
                if (index >= made.Voxels.size() || index >= made.Covers.size()) {
                    Check(false, "a voxel index is in range");
                    return;
                }
                const auto& v = made.Voxels[index];
                se::VoxelRecord r;
                r.Position = v.Position, r.Normal = v.Normal, r.Tangent = v.Tangent, r.Cover = made.Covers[index];
                const float cell = c.LodError;
                const auto back = se::VoxelRecord::Unpack(r.Pack(c.Bounds, cell).data(), c.Bounds, cell);
                const glm::ivec3 key(glm::floor((v.Position - corner) / cell));
                if (!occupied.emplace(cell, key.x, key.y, key.z).second) ++repeated;
                glm::vec3 half;
                if (!se::LeafVoxels::IsBox(back.Cover, half)) {
                    ++singles;
                    continue;
                }
                const glm::vec3 lo = corner + glm::vec3(key) * cell;
                if (glm::any(glm::lessThanEqual(half, glm::vec3(0))) || glm::any(glm::lessThan(back.Position - half, lo)) ||
                    glm::any(glm::greaterThan(back.Position + half, lo + cell))) ++outside;
            }
        }
    }
    size_t mixed = 0;
    for (size_t part = 0; part < plant.size() && !occupied.empty(); ++part) {
        const auto& made = plant[part];
        if (made.Solid) continue;
        for (const auto& c : made.Mesh.Clusters) {
            if (!c.Voxels || c.LodError < std::get<0>(*occupied.begin())) continue;
            for (uint32_t i = c.FirstIndex; i < c.FirstIndex + c.TriangleCount * 3; i += 3) {
                if (i != c.FirstIndex && made.Mesh.Indices[i] == made.Mesh.Indices[i - 1]) continue;
                const size_t index = made.Mesh.Indices[i] - parts[part].Vertices->size();
                if (index >= made.Voxels.size()) {
                    Check(false, "a leaf voxel index is in range");
                    return;
                }
                const glm::ivec3 key(glm::floor((made.Voxels[index].Position - corner) / c.LodError));
                mixed += occupied.count({c.LodError, key.x, key.y, key.z});
            }
        }
    }
    std::printf("wood triangles %zu, loose voxels sharing wood cells %zu\n", triangles, mixed);
    Check(mixed == 0, "wood cells have no separate loose voxel");
    std::printf("wood cells %zu, repeated %zu, outside %zu, single triangles %zu\n", occupied.size(), repeated, outside, singles);
    if (occupied.empty()) std::printf("no solid part reaches the voxel levels\n");
    Check(repeated == 0 && outside == 0, "wood boxes neither overlap nor leave their cell");
    Check(singles == 0, "solid wood has no camera-facing triangles");
}

// Include the light direction. Sample the trunk more finely than the full canopy, since
// the canopy test alone often has too few interior samples at the coarsest levels.
void CheckTrunk(const std::vector<Crown>& parts, const glm::vec4& sphere, float cell) {
    const glm::vec3 views[] = {{1, 0, 0}, {0, 0, 1}, {1, 0, 1}, {-1, 0, 1}, {0.6f, -0.3f, 0.7f}, {0.3214f, -0.7660f, 0.5567f}};
    size_t sampled = 0;
    double worst = 0.0;
    for (const auto& view : views) {
        Picture source(view, sphere, sphere.w / 256.0f), drawn = source;
        for (const auto& part : parts) {
            if (!part.voxels.Solid) continue;
            const auto& mesh = part.voxels.Mesh;
            for (uint32_t c = 0; c < mesh.Clusters.size(); ++c) {
                const auto& k = mesh.Clusters[c];
                if (k.Level == 0) part.Draw(source, mesh, c);
                if (DrawnAt(mesh, k, cell)) part.Draw(drawn, mesh, c);
            }
        }
        size_t interior = 0;
        // Keep the same 3/16-cell inset when increasing the sampling resolution.
        const int edge = std::max(1, static_cast<int>(std::ceil(cell * 0.1875f / source.step)));
        const double missing = drawn.Holes(source, &interior, edge);
        std::printf("    view % .2f % .2f % .2f: %zu interior samples, %.2f %% open\n", view.x, view.y, view.z, interior, 100.0 * missing);
        if (interior) ++sampled, worst = std::max(worst, missing);
    }
    std::printf("    wood interior: %zu of 6 directions measurable, worst open %.2f %%\n", sampled, 100.0 * worst);
    if (sampled) Check(worst < 0.05, "solid wood closes the trunk without leaves from each measured direction");
}

// The whole plant from one side: its parts drawn at the level where voxels of `cell` are, or what stands for them.
void CheckPlant(const std::vector<se::LeafVoxelPart>& parts, const std::vector<se::LeafVoxelMesh>& plant, bool checkWood) {
    std::vector<Crown> drawn;
    float              finest = 0.0f, coarsest = 0.0f;
    glm::vec4          all(0.0f);
    for (size_t i = 0; i < parts.size(); ++i) {
        drawn.push_back({*parts[i].Vertices, *parts[i].Indices, plant[i], {}});
        for (const se::ClusterMeshCluster& c : plant[i].Mesh.Clusters)
            if (c.Voxels) finest = finest > 0.0f ? std::min(finest, c.LodError) : c.LodError, coarsest = std::max(coarsest, c.LodError);
        for (const se::ClusterMeshGroup& g : plant[i].Mesh.Groups)
            if (g.LodBounds.w > all.w) all = g.LodBounds;
    }
    size_t before = SIZE_MAX;
    bool   fewer  = true;
    for (float cell = finest; cell > 0.0f && cell <= coarsest * 1.01f; cell *= 2.0f) {
        Picture truth({0.6f, -0.3f, 0.7f}, all, cell), ours = truth, trunk = truth, wood = truth;
        size_t  number[2] = {};
        bool solidVoxels = false;
        for (const Crown& part : drawn) {
            const se::ClusterMesh& mesh  = part.voxels.Mesh;
            const bool             solid = part.voxels.Solid != 0;
            for (uint32_t c = 0; c < mesh.Clusters.size(); ++c) {
                const se::ClusterMeshCluster& k = mesh.Clusters[c];
                if (k.Level == 0) part.Draw(truth, mesh, c);
                if (k.Level == 0 && solid) part.Draw(trunk, mesh, c);
                if (!DrawnAt(mesh, k, cell)) continue;
                part.Draw(ours, mesh, c);
                if (solid) part.Draw(wood, mesh, c);
                solidVoxels |= solid && k.Voxels;
                number[k.Voxels] += Things(mesh, k);
            }
        }
        std::printf("  cells of %.3f m: %7zu triangles, %7zu voxels, %6.1f %% covered (%4.1f %% apart); trunk %5.1f %%, holes %4.1f %%\n", cell, number[0], number[1],
                    100.0 * ours.Covered() / truth.Covered(), 100.0 * ours.Apart(truth, 4), 100.0 * wood.Covered() / std::max(trunk.Covered(), 1.0), 100.0 * ours.Holes(trunk));
        const double off = CheckShown(drawn, all, cell);
        if (number[1] > 1000) Check(off < 0.07, "bark and leaves show as much as on the plant, within 7 points");
        if (number[1] > 1000) Check(std::abs(ours.Covered() / truth.Covered() - 1.0) < 0.06, "within 6 % of the whole plant's cover");
        Check(ours.Holes(trunk) < 0.05, "the trunk lets nothing through");
        if (solidVoxels && checkWood) CheckTrunk(drawn, all, cell);
        fewer  = fewer && number[0] + number[1] < before;
        before = number[0] + number[1];
    }
    Check(fewer, "the whole plant takes less at each level");
    if (finest > 0.0f) CheckCuts(drawn, all, finest);
}

// What the 24 bytes the GPU reads (VoxelRecord) lose of each voxel.
void CheckRecords(const std::vector<se::LeafVoxelMesh>& plant) {
    const glm::vec3 ways[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, glm::normalize(glm::vec3(0.6f, -0.3f, 0.7f)), glm::normalize(glm::vec3(-0.5f, 0.8f, 0.2f))};
    double          sides = 0.0, sidesSeen = 0.0, turned = 0.0, worstPlace = 0.0, worstTurn = 0.0, worstTexel = 0.0, worstBox = 0.0;
    size_t          voxels = 0;
    bool            kept   = true;
    for (const se::LeafVoxelMesh& made : plant) {
        uint32_t first = UINT32_MAX;  // (the voxels stand after the input's vertices)
        for (const se::ClusterMeshCluster& c : made.Mesh.Clusters)
            for (uint32_t i = c.FirstIndex; c.Voxels && i < c.FirstIndex + 3 * c.TriangleCount; ++i) first = std::min(first, made.Mesh.Indices[i]);
        for (const se::ClusterMeshCluster& c : made.Mesh.Clusters)
            for (uint32_t i = c.FirstIndex; c.Voxels && i < c.FirstIndex + 3 * c.TriangleCount; i += 3) {
                if (i > c.FirstIndex && made.Mesh.Indices[i] == made.Mesh.Indices[i - 1]) continue;
                const uint32_t         n = made.Mesh.Indices[i] - first;
                const se::ModelVertex& v = made.Voxels[n];
                se::VoxelRecord        r;
                r.Position = v.Position, r.Normal = v.Normal, r.Tangent = v.Tangent, r.TexCoord = v.TexCoord, r.Cover = made.Covers[n];
                r.Bones = (n * 2654435761u) >> 10, r.Side = (n & 1u) ? -1.0f : 1.0f;
                const se::VoxelRecord back = se::VoxelRecord::Unpack(r.Pack(c.Bounds, c.LodError).data(), c.Bounds, c.LodError);
                kept                       = kept && back.Bones == r.Bones && back.Side == r.Side;
                worstPlace                 = std::max<double>(worstPlace, glm::length(back.Position - r.Position) / c.LodError);
                const double turn          = std::acos(std::min(glm::dot(back.Normal, glm::normalize(r.Normal)), 1.0f));
                turned += turn, worstTurn = std::max(worstTurn, turn), ++voxels;
                worstTexel = std::max<double>(worstTexel, glm::length(back.TexCoord - r.TexCoord) / std::max(1.0f, glm::length(r.TexCoord)));
                glm::vec3 half, was;
                if (se::LeafVoxels::IsBox(r.Cover, was)) {
                    kept     = kept && se::LeafVoxels::IsBox(back.Cover, half);
                    worstBox = std::max<double>(worstBox, glm::length(half - was) / c.LodError);
                    continue;
                }
                for (const glm::vec3& way : ways) {
                    const double side = se::LeafVoxels::Side(r.Cover, way) / c.LodError, read = se::LeafVoxels::Side(back.Cover, way) / c.LodError;
                    sides += (read * read - side * side), sidesSeen += side * side;
                }
            }
    }
    std::printf("  %zu voxels in 24 bytes each: place off by %.4f of a cell at most, normal %.3f degrees (%.3f at most), texture %.5f, box %.5f of a cell, area covered %+.3f %%\n", voxels,
                worstPlace, glm::degrees(turned / static_cast<double>(std::max<size_t>(voxels, 1))), glm::degrees(worstTurn), worstTexel, worstBox, 100.0 * sides / std::max(sidesSeen, 1e-9));
    Check(kept, "a record keeps the bones, the side of the bitangent and what is a box");
    Check(worstPlace < 0.05 && worstBox < 0.01, "... the place within a twentieth of a cell, a box within a hundredth");
    Check(worstTurn < glm::radians(0.2) && worstTexel < 0.001, "... the normal within 0.2 degrees, the texture's place within a thousandth");
    Check(std::abs(sides / std::max(sidesSeen, 1e-9)) < 0.005, "... and covers as much, within half a percent");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("leaf_voxels_check <model> [--wood]\n"), 2;
    const auto model = se::AssimpModelLoader().Load(argv[1]);
    if (!model) return std::printf("cannot read %s\n", argv[1]), 2;
    const bool wood = argc > 2 && std::strcmp(argv[2], "--wood") == 0;
    int crowns = 0, wrong = 0;
    for (const se::MaterialData& m : model->Materials) {
        std::string name = m.Name;
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool foliage = name.find("leaves") != std::string::npos || name.find("twig") != std::string::npos;
        if (m.Leaf != foliage) std::printf("%s: %s\n", m.Name.c_str(), foliage ? "a leaf read as solid" : "a solid part read as a leaf"), ++wrong;
    }
    std::vector<se::LeafVoxelPart> parts;
    for (const se::SubMeshData& sub : model->SubMeshes) {
        parts.push_back({&sub.Vertices, &sub.Indices});
        const se::ClusterMeshInput in    = se::ClusterInputOf(parts.back());
        const bool                 suits = se::LeafVoxels::Suits(in);
        std::printf("mesh of %zu triangles: %s\n", sub.Indices.size() / 3, suits ? "a crown" : "not a crown");
        if (!suits) continue;
        ++crowns;
        if (wood) continue;
        Crown crown{sub.Vertices, sub.Indices, se::LeafVoxels::Build(sub.Vertices, sub.Indices), se::ClusterMesh::Build(in)};
        CheckGraph(crown);
        for (float away : {10.0f, 30.0f, 60.0f, 120.0f, 250.0f}) CheckCut(crown, away, glm::radians(60.0f), 1080.0f);
        for (uint32_t level = 1; level < crown.voxels.Mesh.Levels.size() && level <= 4; ++level) CheckCover(crown, level);
    }
    const auto t0    = std::chrono::steady_clock::now();
    const auto plant = se::LeafVoxels::BuildPlant(parts);
    std::printf("the whole plant, made in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    for (const auto& part : plant) {
        uint32_t largest = 0;
        for (const auto& cluster : part.Mesh.Clusters) largest = std::max(largest, cluster.TriangleCount);
        std::printf("largest cluster: %u triangles\n", largest);
        Check(largest <= se::ClusterMesh::kMaxTriangles, "each cluster fits the triangle mask");
    }
    if (wood || se::LeafVoxels::GridWood()) CheckWood(parts, plant);
    CheckPlant(parts, plant, wood || se::LeafVoxels::GridWood());
    CheckHandOver(plant);
    CheckRecords(plant);
    Check(wrong == 0, "leaves, and only leaves, let light through");
    Check(crowns > 0, "the model has a crown");
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
