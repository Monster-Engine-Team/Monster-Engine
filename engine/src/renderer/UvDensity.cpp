#include "engine/renderer/UvDensity.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <glm.hpp>
#include <utility>

#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

constexpr uint32_t kMostTriangles = 4096;   // looked at, spread over the mesh
constexpr float    kStretched     = 0.02f;  // of the surface may lie less densely than what is answered

template <class T>
T Read(const std::vector<uint8_t>& bytes, size_t at) {
    T v;
    std::memcpy(&v, bytes.data() + at, sizeof v);
    return v;
}

// The least the map advances for a unit along the triangle, in any direction, and the triangle's area.
std::pair<float, float> LeastDensity(const UvCorner (&t)[3]) {
    const glm::vec3 a = t[1].at - t[0].at, b = t[2].at - t[0].at;
    const float     area = 0.5f * glm::length(glm::cross(a, b)), along = glm::length(a);
    if (!(area > 1e-12f)) return {0.0f, 0.0f};
    const float     bx = glm::dot(b, a) / along, by = 2.0f * area / along;  // b in the triangle's own plane, a along x
    const glm::vec2 du = (t[1].uv - t[0].uv) / along, dv = (t[2].uv - t[0].uv - du * bx) / by;
    const float     sum = glm::dot(du, du) + glm::dot(dv, dv), det = du.x * dv.y - du.y * dv.x;
    return {std::sqrt(std::max(0.5f * (sum - std::sqrt(std::max(sum * sum - 4.0f * det * det, 0.0f))), 0.0f)), area};
}

}  // namespace

float UvPerUnitOf(size_t triangles, const std::function<UvCorner(size_t k)>& corner) {
    std::vector<std::pair<float, float>> found;
    float                                whole = 0.0f;
    for (size_t t = 0, step = std::max<size_t>(triangles / kMostTriangles, 1); t < triangles; t += step) {
        const UvCorner corners[3] = {corner(3 * t), corner(3 * t + 1), corner(3 * t + 2)};
        found.push_back(LeastDensity(corners));
        whole += found.back().second;
    }
    std::sort(found.begin(), found.end());
    float under = 0.0f;
    for (const auto& [density, area] : found)
        if ((under += area) > kStretched * whole) return density;
    return 0.0f;
}

float UvPerUnitOf(const VertexArray& mesh) {
    const auto& buffers = mesh.GetVertexBuffers();
    const auto& ib      = mesh.GetIndexBuffer();
    if (buffers.empty() || !buffers[0] || !ib) return 0.0f;
    const std::vector<uint8_t>*  bytes   = buffers[0]->CpuCopy();
    const std::vector<uint32_t>* indices = ib->CpuCopy();
    const auto&                  e       = buffers[0]->GetLayout().GetElements();
    if (!bytes || !indices || e.size() < 3 || e[0].Type != ShaderDataType::Float3 || e[2].Type != ShaderDataType::Float2) return 0.0f;
    const size_t stride = buffers[0]->GetLayout().GetStride(), vertices = bytes->size() / stride;
    if (std::any_of(indices->begin(), indices->end(), [&](uint32_t v) { return v >= vertices; })) return 0.0f;
    return UvPerUnitOf(indices->size() / 3, [&](size_t k) {
        const size_t at = (*indices)[k] * stride;
        return UvCorner{Read<glm::vec3>(*bytes, at + e[0].Offset), Read<glm::vec2>(*bytes, at + e[2].Offset)};
    });
}

}  // namespace se
