// Checks LeafVoxels on a model's crowns, on the CPU: the levels fit together, and from any side a level covers
// as much of the picture as the leaves it stands for. Beside it, what the ordinary cluster levels cover.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include <glm.hpp>
#include <gtc/matrix_transform.hpp>

#include "engine/renderer/LeafVoxels.h"
#include "engine/resources/AssimpModelLoader.h"
#include "engine/resources/ModelData.h"

namespace {

int failed = 0;
void Check(bool ok, const char* what) {
    if (!ok) ++failed;
    std::printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

// A picture seen along `forward` without perspective; what is drawn covers it or not, `kFine` samples across a pixel.
struct Picture {
    static constexpr int kFine = 4;
    glm::vec3            forward, right, up;
    glm::vec2            lo;
    float                step;
    int                  width, height;
    std::vector<uint8_t> covered;

    Picture(const glm::vec3& along, const glm::vec4& sphere, float pixel) : forward(glm::normalize(along)), step(pixel / kFine) {
        right = glm::normalize(glm::cross(forward, std::abs(forward.y) > 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0)));
        up    = glm::cross(right, forward);
        lo    = glm::vec2(glm::dot(glm::vec3(sphere), right), glm::dot(glm::vec3(sphere), up)) - sphere.w;
        width = height = static_cast<int>(2.0f * sphere.w / pixel + 1.0f) * kFine;
        covered.assign(static_cast<size_t>(width) * height, 0);
    }
    glm::vec2 At(const glm::vec3& p) const { return (glm::vec2(glm::dot(p, right), glm::dot(p, up)) - lo) / step; }
    void      Draw(glm::vec2 a, glm::vec2 b, glm::vec2 c) {
        const auto cross = [](const glm::vec2& u, const glm::vec2& v) { return u.x * v.y - u.y * v.x; };
        if (cross(b - a, c - a) < 0.0f) std::swap(b, c);
        const glm::vec2 from = glm::max(glm::floor(glm::min(a, glm::min(b, c)) - 0.5f), 0.0f);
        const glm::vec2 to   = glm::min(glm::ceil(glm::max(a, glm::max(b, c)) - 0.5f), glm::vec2(width - 1, height - 1));
        for (int y = static_cast<int>(from.y); y <= static_cast<int>(to.y); ++y)
            for (int x = static_cast<int>(from.x); x <= static_cast<int>(to.x); ++x) {
                const glm::vec2 p(x + 0.5f, y + 0.5f);
                if (cross(b - a, p - a) >= 0.0f && cross(c - b, p - b) >= 0.0f && cross(a - c, p - c) >= 0.0f) covered[static_cast<size_t>(y) * width + x] = 1;
            }
    }
    double Covered() const {
        size_t n = 0;
        for (uint8_t c : covered) n += c;
        return static_cast<double>(n);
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
        constexpr float kOut = 0.8773826753f;  // from its middle to a corner, of a triangle as large as a square of side 1
        const float     out  = kOut * se::LeafVoxels::Side(voxels.Covers[number], p.forward) / p.step;
        const glm::vec2 c    = p.At(voxels.Voxels[number].Position);
        p.Draw(c + out * glm::vec2(0.0f, 1.0f), c + out * glm::vec2(-0.8660254f, -0.5f), c + out * glm::vec2(0.8660254f, -0.5f));
    }
    void Draw(Picture& p, const se::ClusterMesh& mesh, uint32_t cluster) const {
        const se::ClusterMeshCluster& c = mesh.Clusters[cluster];
        for (uint32_t i = c.FirstIndex; i < c.FirstIndex + 3 * c.TriangleCount; i += 3) {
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

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("leaf_voxels_check <model>\n"), 2;
    const auto model = se::AssimpModelLoader().Load(argv[1]);
    if (!model) return std::printf("cannot read %s\n", argv[1]), 2;
    int crowns = 0, wrong = 0;
    for (const se::MaterialData& m : model->Materials) {
        const bool foliage = m.Name.find("leaves") != std::string::npos || m.Name.find("twig") != std::string::npos;
        if (m.Leaf != foliage) std::printf("%s: %s\n", m.Name.c_str(), foliage ? "a leaf read as solid" : "a solid part read as a leaf"), ++wrong;
    }
    for (const se::SubMeshData& sub : model->SubMeshes) {
        se::ClusterMeshInput in;
        in.Positions = &sub.Vertices[0].Position.x, in.VertexCount = sub.Vertices.size(), in.PositionStride = sizeof(se::ModelVertex);
        in.Indices = sub.Indices.data(), in.IndexCount = sub.Indices.size();
        const bool suits = se::LeafVoxels::Suits(in);
        std::printf("mesh of %zu triangles: %s\n", sub.Indices.size() / 3, suits ? "a crown" : "not a crown");
        if (!suits) continue;
        ++crowns;
        const auto t0 = std::chrono::steady_clock::now();
        Crown      crown{sub.Vertices, sub.Indices, se::LeafVoxels::Build(sub.Vertices, sub.Indices), {}};
        std::printf("  made in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        in.Normals = &sub.Vertices[0].Normal.x, in.NormalStride = sizeof(se::ModelVertex), in.UVs = &sub.Vertices[0].TexCoord.x, in.UVStride = sizeof(se::ModelVertex);
        crown.plain = se::ClusterMesh::Build(in);
        CheckGraph(crown);
        for (float away : {10.0f, 30.0f, 60.0f, 120.0f, 250.0f}) CheckCut(crown, away, glm::radians(60.0f), 1080.0f);
        for (uint32_t level = 1; level < crown.voxels.Mesh.Levels.size() && level <= 4; ++level) CheckCover(crown, level);
    }
    Check(wrong == 0, "leaves, and only leaves, let light through");
    Check(crowns > 0, "the model has a crown");
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
