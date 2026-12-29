#pragma once
// Smaller texels where surfaces are close to each other.
//
// Light changes over a length that goes with the distance to what stands around: a texel should be no
// larger than a part of it. That distance is measured with rays at points all over the surfaces and
// kept in an octree: a cell is halved as long as something in it asks for smaller texels. The surfaces
// are then cut along the cells, and the pieces of one size of texel go to a mesh of their own.
//
// The edge of a shadow can fall far from everything. So a quick look at the light at the same points
// asks for smaller texels too, where it changes much within one.
//
// Where nothing is near and the light is as good as flat, texels are larger than the map's own: a floor in
// the open would else cost as much, metre by metre, as the corner of a room.
//
// There is one octree for each of the six ways a surface can face, so that a wall is not made fine by
// what stands behind it. Neighbouring cells are at most one level apart.
#include <functional>
#include <span>
#include <unordered_set>

#include "engine/lightbake/Scene.h"
#include "engine/lightbake/Tracer.h"

namespace se::bake {

using AskNear = std::function<std::vector<Nearness>(std::span<const Place>)>;
using AskGlimpse = std::function<std::vector<float>(std::span<const Place>)>;  // the light there, roughly: its luminance

struct LevelAsk {
    int   finest  = 2;     // levels under the map's own texel, each half the one before. 0: none
    int   coarser = 0;     // levels over it, each twice the one before
    float part   = 8.0f;   // of the distance to what stands around: the largest texel wanted
    float leaf   = 8.0f;   // side of a cell in its own texels
    float change = 0.02f;  // of the light, the most a texel's quarter may bring
    int   rays   = 2;      // how many times the paths each level gets of the one before: small texels are where light bounces most
    float gap    = 0.05f;  // places less open than this, in metres, keep the map's own texel: nobody sees into them
    float calm   = 8.0f;   // texels over the map's own have to be this many times smaller than `part` says
    float bend   = 0.02f;  // and of the light, the most one of them may be off the plane through those round it
};

struct LevelCount {
    std::vector<double> area;  // m2 at each level, the largest texels first
    size_t              samples = 0, cells = 0, sloped = 0;  // `sloped`: smallest cells that asked for more because of their light
    int                 before = 0, after = 0;  // triangles
};

class Octree {
   public:
    Octree(double cell, int finest);

    void Ask(const glm::dvec3& at, int side, int level);  // the cell of this level there has to exist
    void Balance();                                       // after the last Ask
    int  LevelAt(const glm::dvec3& at, int side) const;

    // Cells are numbered from 0 in units of the finest one.
    glm::ivec3 Number(const glm::dvec3& at) const;
    double     Plane(int axis, int number) const;  // where the lower side of that number is
    bool       Halved(int side, int level, const glm::ivec3& cell) const;
    int        Finest() const { return finest_; }
    size_t     Cells() const;

   private:
    double                                    unit_;
    int                                       finest_;
    std::vector<std::unordered_set<uint64_t>> halved_;  // by level
};

// 0 to 5: the axis nearest to the direction, and which way along it.
int SideOf(const glm::dvec3& face);

// The scene with its surfaces cut by level, the same shapes with no gap between two pieces. The new
// meshes come after the old ones; `density` gets the texels a metre of each. Only for the map: rays go
// on using the scene as it was. Meshes of `byVertex` are left as they are.
Scene CutByLevels(const Scene& scene, const AskNear& near, const AskGlimpse& glimpse, float texelsPerMetre, const LevelAsk& ask, const std::vector<uint8_t>& byVertex, std::vector<float>& density, LevelCount* count = nullptr);

}  // namespace se::bake
