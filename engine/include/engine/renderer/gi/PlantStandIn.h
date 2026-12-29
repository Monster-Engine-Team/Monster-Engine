#pragma once
// What the voxels of the indirect light are given of a plant in place of what is drawn of it.
//
// A crown is not a surface: a voxel its leaves only partly fill must let light by, or the ground under a wood is black.
// Its leaves go in as dots, each filling the one voxel it is in. A voxel of side v turns 1.5 v^2 of itself to a ray on the
// mean, a leaf of area a half of a: with area / (3 v^2) dots the light that comes through is what Beer's law gives for
// leaves lying every way (extinction half their area to the volume), whatever the voxel's size. The dots are in random
// order, so that the first n of them are a fair choice of n.
//
// What is solid (a trunk) goes in as its own triangles where the voxels are finer than kSolidVoxel, as dots where they
// are coarser: a trunk 0.4 m wide in voxels of 1.6 m would be a wall.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se {
struct TextureMaterial;
class VertexArray;

namespace gi {

// Where a cut-out leaf is, from its alpha picture (white: leaf), the bottom row first as textures are loaded.
struct LeafMask {
    int                  Width = 0, Height = 0;
    std::vector<uint8_t> Alpha;

    static LeafMask Read(const std::string& path);  // empty where it cannot be read
    bool            Leaf(const glm::vec2& uv) const;  // (all of it where there is no picture)
};

class PlantStandIn {
   public:
    static constexpr float  kSolidVoxel = 0.25f;  // m
    static constexpr float  kFinest     = 0.125f; // m, the finest voxel there are dots enough for
    static constexpr size_t kMostDots   = 16384;  // of a part

    struct Part {
        std::shared_ptr<VertexArray>     Mesh;
        std::shared_ptr<TextureMaterial> Look;
        float                            LeafArea = 0.0f;  // m2 of leaf the dots stand for; 0: not dots, a solid mesh
        bool                             Solid    = false; // of a solid thing: triangles in fine voxels, dots in coarse ones
        // How many of its indices go into voxels of this size, the plant drawn `scale` times as big.
        uint32_t IndicesAt(float voxel, float scale) const;
    };
    // The vertices are 8 floats each: position, normal, texture coordinate.
    struct Source {
        const std::vector<float>&        Vertices;
        const std::vector<uint32_t>&     Indices;
        std::shared_ptr<TextureMaterial> Look;
    };
    void AddLeaves(const Source& leaves, const LeafMask& mask);
    // Twigs too thin for any voxel: dots only.
    void AddTwigs(const Source& twigs);
    // Its dots; `SetSolidMesh` then gives the triangles for fine voxels (a coarse level of detail will do).
    void AddSolid(const Source& solid);
    void SetSolidMesh(const TextureMaterial* look, std::shared_ptr<VertexArray> mesh);

    const std::vector<Part>& Parts() const { return parts_; }

    static size_t DotsFor(float leafArea, float voxel);
    // `count` points spread evenly over the triangles, those off the mask left out; `area`: that of the leaves.
    static std::vector<glm::vec3> Scatter(const std::vector<float>& vertices, const std::vector<uint32_t>& indices, const LeafMask& mask, float& area);

   private:
    // `sides`: of 1 m2 of the triangles, how much is one side of a leaf (a closed thing has half its skin turned away).
    void AddDots(const Source& from, const LeafMask& mask, float sides, bool solid);

    std::vector<Part> parts_;
};

}  // namespace gi
}  // namespace se
