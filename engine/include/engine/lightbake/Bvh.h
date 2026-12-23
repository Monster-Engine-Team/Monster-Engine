#pragma once
// Rays against the scene's triangles, on the processor. No gap between two triangles that share an
// edge. The atlas uses it; the tracer on the graphics card has its own.
#include <cstdint>
#include <functional>
#include <memory>

#include "engine/lightbake/Scene.h"

namespace se::bake {

struct Hit {
    double   distance = 0.0;
    uint32_t mesh = 0, triangle = 0;  // the triangle's number inside its mesh
    float    u = 0.0f, v = 0.0f;      // weights of its second and third corners
    bool     back = false;            // met from behind
};

class Bvh {
   public:
    // Keeps a reference: the scene has to outlive it. `crossed`: with what rays may cross (Material::through).
    explicit Bvh(const Scene& scene, bool crossed = true);
    ~Bvh();

    // Cut-out materials let a ray through where their texture is empty. `direction` has length 1.
    bool Closest(const glm::dvec3& from, const glm::dvec3& direction, double nearest, double farthest, Hit& hit) const;
    bool Blocked(const glm::dvec3& from, const glm::dvec3& direction, double nearest, double farthest) const;
    // How many shut things a point is in, as a ray from it tells: the faces it leaves through less those it
    // enters through, all the way out. What touches or overlaps does not change that. 0 or less: in none.
    int  Depth(const glm::dvec3& from, const glm::dvec3& direction) const;
    // Whether `is` says so of any triangle, given its three corners, whose own box meets this one.
    bool Any(const glm::dvec3& low, const glm::dvec3& high, const std::function<bool(const vec3*)>& is) const;

   private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}  // namespace se::bake
