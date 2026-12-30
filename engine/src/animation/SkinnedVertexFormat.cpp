#include "engine/animation/SkinnedVertexFormat.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>

#include "engine/renderer/AutoClusters.h"

namespace se {

namespace {

struct WideVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    glm::vec3 tangent;
    glm::vec3 bitangent;
    int32_t   bones[4];
    float     weights[4];
};
static_assert(sizeof(WideVertex) == 88);

struct CompactVertex {
    glm::vec3 position;
    uint32_t  normal;
    uint32_t  tangent;
    uint32_t  bitangent;
    int16_t   bones[4];
    uint32_t  weights;
};
static_assert(sizeof(CompactVertex) == 36);  // the texture coordinates follow

const void* At(size_t offset) { return reinterpret_cast<const void*>(offset); }

WideVertex Wide(const SkinnedVertex& v) {
    WideVertex w{v.Position, v.Normal, v.TexCoord, v.Tangent, v.Bitangent, {}, {}};
    for (int i = 0; i < 4; ++i) w.bones[i] = v.BoneIds[i], w.weights[i] = v.BoneWeights[i];
    return w;
}

CompactVertex Compact(const SkinnedVertex& v) {
    CompactVertex c{v.Position, PackDirection(v.Normal), PackDirection(v.Tangent), PackDirection(v.Bitangent), {}, 0};
    for (int i = 0; i < 4; ++i) c.bones[i] = static_cast<int16_t>(v.BoneIds[i]);
    c.weights = AutoClusters::PackSkin(v).y;
    return c;
}

uint16_t Fraction(float x) { return static_cast<uint16_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 65535.0f)); }

void Attribute(GLuint location, GLint size, GLenum type, GLboolean normalized, uint32_t stride, size_t offset) {
    glEnableVertexAttribArray(location);
    glVertexAttribPointer(location, size, type, normalized, static_cast<GLsizei>(stride), At(offset));
}

void BoneAttribute(GLenum type, uint32_t stride, size_t offset) {
    glEnableVertexAttribArray(5);
    glVertexAttribIPointer(5, 4, type, static_cast<GLsizei>(stride), At(offset));
}

}  // namespace

bool SkinnedVertexFormat::CompactEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("SE_COMPACT_VERTICES");
        return !(e && e[0] == '0');
    }();
    return on;
}

uint32_t SkinnedVertexFormat::Stride() const {
    if (!compact) return sizeof(WideVertex);
    return sizeof(CompactVertex) + (shortUv ? 2 * sizeof(uint16_t) : sizeof(glm::vec2));
}

void SkinnedVertexFormat::SetAttributes() const {
    const uint32_t s = Stride();
    if (!compact) {
        Attribute(0, 3, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, position));
        Attribute(1, 3, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, normal));
        Attribute(2, 2, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, uv));
        Attribute(3, 3, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, tangent));
        Attribute(4, 3, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, bitangent));
        BoneAttribute(GL_INT, s, offsetof(WideVertex, bones));
        Attribute(6, 4, GL_FLOAT, GL_FALSE, s, offsetof(WideVertex, weights));
        return;
    }
    Attribute(0, 3, GL_FLOAT, GL_FALSE, s, offsetof(CompactVertex, position));
    Attribute(1, 4, GL_INT_2_10_10_10_REV, GL_TRUE, s, offsetof(CompactVertex, normal));
    Attribute(2, 2, shortUv ? GL_UNSIGNED_SHORT : GL_FLOAT, shortUv ? GL_TRUE : GL_FALSE, s, sizeof(CompactVertex));
    Attribute(3, 4, GL_INT_2_10_10_10_REV, GL_TRUE, s, offsetof(CompactVertex, tangent));
    Attribute(4, 4, GL_INT_2_10_10_10_REV, GL_TRUE, s, offsetof(CompactVertex, bitangent));
    BoneAttribute(GL_SHORT, s, offsetof(CompactVertex, bones));
    Attribute(6, 4, GL_UNSIGNED_BYTE, GL_TRUE, s, offsetof(CompactVertex, weights));
}

uint32_t PackDirection(const glm::vec3& direction) {
    const float length = glm::length(direction);
    if (!(length > 0.0f)) return 0;
    const auto axis = [length](float x) { return static_cast<uint32_t>(std::lround(std::clamp(x / length, -1.0f, 1.0f) * 511.0f)) & 1023u; };
    return axis(direction.x) | (axis(direction.y) << 10) | (axis(direction.z) << 20);
}

std::vector<uint8_t> PackSkinnedVertices(const std::vector<SkinnedVertex>& vertices, bool compact, SkinnedVertexFormat& format) {
    const auto inside = [](const SkinnedVertex& v) { return v.TexCoord.x >= 0.0f && v.TexCoord.x <= 1.0f && v.TexCoord.y >= 0.0f && v.TexCoord.y <= 1.0f; };
    format            = {.compact = compact, .shortUv = compact && std::all_of(vertices.begin(), vertices.end(), inside)};
    const size_t         stride = format.Stride();
    std::vector<uint8_t> bytes(vertices.size() * stride);
    uint8_t*             to = bytes.data();
    for (const SkinnedVertex& v : vertices) {
        if (!compact) {
            const WideVertex w = Wide(v);
            std::memcpy(to, &w, sizeof(w));
        } else {
            const CompactVertex c     = Compact(v);
            const uint16_t      uv[2] = {Fraction(v.TexCoord.x), Fraction(v.TexCoord.y)};
            std::memcpy(to, &c, sizeof(c));
            if (format.shortUv) std::memcpy(to + sizeof(c), uv, sizeof(uv));
            else std::memcpy(to + sizeof(c), &v.TexCoord, sizeof(v.TexCoord));
        }
        to += stride;
    }
    return bytes;
}

}  // namespace se
