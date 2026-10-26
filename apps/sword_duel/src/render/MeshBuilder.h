#pragma once
/**
 * MeshBuilder - Builds engine VertexArrays (position, normal, uv) from code.
 *
 * Used for the swords and props, which have no model files. Every shape is appended
 * flat-shaded so hard edges (blade bevels, guards) catch the light.
 */

#include <memory>
#include <vector>

#include "../core/DuelMath.h"

namespace se {
class VertexArray;
}

namespace SwordDuel {

class MeshBuilder {
   public:
    void Triangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c);
    void Quad(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d);
    void Box(const glm::vec3& center, const glm::vec3& halfExtents);
    void Cylinder(const glm::vec3& base, float height, float radiusBottom, float radiusTop, int segments,
                  bool caps = true);
    void Sphere(const glm::vec3& center, const glm::vec3& radii, int segments, int rings);
    void Dome(const glm::vec3& center, const glm::vec3& radii, int segments, int rings);  // upper half, open base
    // Double-edged blade along +Y, edges along +/-Z, flats facing +/-X.
    void Blade(float baseY, float length, float baseWidth, float tipWidth, float thickness, float pointLength);

    std::shared_ptr<se::VertexArray> Build() const;
    bool                             Empty() const { return indices_.empty(); }

   private:
    void Vertex(const glm::vec3& p, const glm::vec3& n, const glm::vec2& uv);

    std::vector<float>    vertices_;
    std::vector<uint32_t> indices_;
};

struct SwordMeshes {
    std::shared_ptr<se::VertexArray> blade, hilt, grip;
};

SwordMeshes BuildSwordMeshes();

}  // namespace SwordDuel
