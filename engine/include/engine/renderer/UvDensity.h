#pragma once

#include <cstdint>
#include <functional>
#include <glm.hpp>

namespace se {

class VertexArray;

// How much of its maps' width a mesh shows in a unit of its length where they are laid out widest, but for a small part of
// it. From its buffers' CPU copies, in the layout model.vert reads (position first, uv third); 0: cannot say.
float UvPerUnitOf(const VertexArray& mesh);

struct UvCorner {
    glm::vec3 at;
    glm::vec2 uv;
};
// The same of any triangles: `corner` answers for the k-th index.
float UvPerUnitOf(size_t triangles, const std::function<UvCorner(size_t k)>& corner);

}  // namespace se
