#include "MeshBuilder.h"

#include "engine/renderer/Buffer.h"
#include "engine/renderer/VertexArray.h"

namespace SwordDuel {

void MeshBuilder::Vertex(const glm::vec3& p, const glm::vec3& n, const glm::vec2& uv) {
    vertices_.insert(vertices_.end(), {p.x, p.y, p.z, n.x, n.y, n.z, uv.x, uv.y});
}

void MeshBuilder::Triangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    glm::vec3 n    = SafeNormalize(glm::cross(b - a, c - a), kUp);
    uint32_t  base = static_cast<uint32_t>(vertices_.size() / 8);
    Vertex(a, n, {0, 0});
    Vertex(b, n, {1, 0});
    Vertex(c, n, {1, 1});
    indices_.insert(indices_.end(), {base, base + 1, base + 2});
}

void MeshBuilder::Quad(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d) {
    glm::vec3 n    = SafeNormalize(glm::cross(b - a, c - a), kUp);
    uint32_t  base = static_cast<uint32_t>(vertices_.size() / 8);
    Vertex(a, n, {0, 0});
    Vertex(b, n, {1, 0});
    Vertex(c, n, {1, 1});
    Vertex(d, n, {0, 1});
    indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
}

void MeshBuilder::Box(const glm::vec3& c, const glm::vec3& h) {
    glm::vec3 p[8];
    for (int i = 0; i < 8; ++i) {
        p[i] = c + glm::vec3((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z);
    }
    Quad(p[0], p[2], p[3], p[1]);  // -z
    Quad(p[4], p[5], p[7], p[6]);  // +z
    Quad(p[0], p[4], p[6], p[2]);  // -x
    Quad(p[1], p[3], p[7], p[5]);  // +x
    Quad(p[0], p[1], p[5], p[4]);  // -y
    Quad(p[2], p[6], p[7], p[3]);  // +y
}

void MeshBuilder::Cylinder(const glm::vec3& base, float height, float r0, float r1, int segments, bool caps) {
    glm::vec3 top = base + kUp * height;
    for (int i = 0; i < segments; ++i) {
        float     a0 = kTwoPi * i / segments, a1 = kTwoPi * (i + 1) / segments;
        glm::vec3 d0(std::cos(a0), 0, std::sin(a0)), d1(std::cos(a1), 0, std::sin(a1));
        Quad(base + d0 * r0, top + d0 * r1, top + d1 * r1, base + d1 * r0);
        if (caps) {
            Triangle(top, top + d1 * r1, top + d0 * r1);
            Triangle(base, base + d0 * r0, base + d1 * r0);
        }
    }
}

void MeshBuilder::Sphere(const glm::vec3& c, const glm::vec3& r, int segments, int rings) {
    auto point = [&](int i, int j) {
        float theta = kPi * j / rings;
        float phi   = kTwoPi * i / segments;
        return c + glm::vec3(std::sin(theta) * std::cos(phi) * r.x, std::cos(theta) * r.y,
                             std::sin(theta) * std::sin(phi) * r.z);
    };
    for (int j = 0; j < rings; ++j) {
        for (int i = 0; i < segments; ++i) {
            glm::vec3 a = point(i, j), b = point(i + 1, j), cc = point(i + 1, j + 1), d = point(i, j + 1);
            if (j == 0) Triangle(a, cc, d);
            else if (j == rings - 1) Triangle(a, b, d);
            else Quad(a, b, cc, d);
        }
    }
}

void MeshBuilder::Dome(const glm::vec3& c, const glm::vec3& r, int segments, int rings) {
    auto point = [&](int i, int j) {
        float theta = 0.5f * kPi * j / rings;
        float phi   = kTwoPi * i / segments;
        return c + glm::vec3(std::sin(theta) * std::cos(phi) * r.x, std::cos(theta) * r.y,
                             std::sin(theta) * std::sin(phi) * r.z);
    };
    for (int j = 0; j < rings; ++j) {
        for (int i = 0; i < segments; ++i) {
            glm::vec3 a = point(i, j), b = point(i + 1, j), cc = point(i + 1, j + 1), d = point(i, j + 1);
            if (j == 0) Triangle(a, cc, d);
            else Quad(a, b, cc, d);
        }
    }
}

void MeshBuilder::Blade(float baseY, float length, float baseWidth, float tipWidth, float thickness,
                        float pointLength) {
    // Diamond cross-section: edges at +/-z, ridge at +/-x.
    auto ring = [&](float y, float halfWidth, float halfThick) {
        return std::array<glm::vec3, 4>{glm::vec3(0, y, halfWidth), glm::vec3(halfThick, y, 0),
                                        glm::vec3(0, y, -halfWidth), glm::vec3(-halfThick, y, 0)};
    };
    float bodyEnd = baseY + length - pointLength;
    auto  r0      = ring(baseY, baseWidth * 0.5f, thickness * 0.5f);
    auto  r1      = ring(bodyEnd, tipWidth * 0.5f, thickness * 0.4f);
    glm::vec3 tip(0, baseY + length, 0);
    for (int i = 0; i < 4; ++i) {
        int n = (i + 1) % 4;
        Quad(r0[i], r0[n], r1[n], r1[i]);
        Triangle(r1[i], r1[n], tip);
    }
    Triangle(r0[0], r0[2], r0[1]);
    Triangle(r0[0], r0[3], r0[2]);
}

std::shared_ptr<se::VertexArray> MeshBuilder::Build() const {
    auto vb = std::make_shared<se::VertexBuffer>(vertices_.data(), static_cast<uint32_t>(vertices_.size() * sizeof(float)));
    vb->SetLayout(se::BufferLayout({{se::ShaderDataType::Float3, "a_Position"},
                                    {se::ShaderDataType::Float3, "a_Normal"},
                                    {se::ShaderDataType::Float2, "a_TexCoord"}}));
    auto ib = std::make_shared<se::IndexBuffer>(indices_.data(), static_cast<uint32_t>(indices_.size()));
    auto va = std::make_shared<se::VertexArray>();
    va->AddVertexBuffer(vb);
    va->SetIndexBuffer(ib);
    return va;
}

SwordMeshes BuildSwordMeshes() {
    // Sword space: origin in the middle of the fist, +Y along the blade, +Z the true edge.
    SwordMeshes meshes;

    MeshBuilder blade;
    blade.Blade(0.095f, 0.93f, 0.048f, 0.034f, 0.009f, 0.16f);
    meshes.blade = blade.Build();

    MeshBuilder hilt;
    hilt.Box({0.0f, 0.082f, 0.0f}, {0.016f, 0.012f, 0.115f});              // cross-guard
    hilt.Box({0.0f, 0.082f, 0.118f}, {0.019f, 0.016f, 0.012f});            // quillon end
    hilt.Box({0.0f, 0.082f, -0.118f}, {0.019f, 0.016f, 0.012f});           // quillon end
    hilt.Box({0.0f, 0.100f, 0.0f}, {0.013f, 0.010f, 0.030f});              // ricasso block
    hilt.Sphere({0.0f, -0.192f, 0.0f}, {0.024f, 0.026f, 0.024f}, 10, 6);   // pommel
    meshes.hilt = hilt.Build();

    MeshBuilder grip;
    grip.Cylinder({0.0f, -0.175f, 0.0f}, 0.245f, 0.0165f, 0.0150f, 10);
    meshes.grip = grip.Build();
    return meshes;
}

}  // namespace SwordDuel
