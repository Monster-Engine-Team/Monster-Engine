#include "engine/renderer/BakedLight.h"

#include <glad/glad.h>

#include <gtc/packing.hpp>
#include <utility>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

// (lightUv.x of a vertex that keeps its light itself: model.frag.)
constexpr float kLightAtVertices = -2.0f;

void ReadSmoothToTheEdge(GLenum target) {
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(target, 0);
}

struct Tangents {
    std::vector<glm::vec3> along, across;  // u's way and v's, square to the normal
};

Tangents TangentsOf(const BakedMesh& mesh) {
    Tangents t{std::vector<glm::vec3>(mesh.position.size(), glm::vec3(0.0f)), std::vector<glm::vec3>(mesh.position.size(), glm::vec3(0.0f))};
    for (size_t i = 0; i + 2 < mesh.index.size(); i += 3) {
        const uint32_t  a = mesh.index[i], b = mesh.index[i + 1], c = mesh.index[i + 2];
        const glm::vec3 p = mesh.position[b] - mesh.position[a], q = mesh.position[c] - mesh.position[a];
        const glm::vec2 u = mesh.uv[b] - mesh.uv[a], v = mesh.uv[c] - mesh.uv[a];
        const float     turn = u.x * v.y - v.x * u.y < 0.0f ? -1.0f : 1.0f;
        for (const uint32_t k : {a, b, c}) t.along[k] += turn * (p * v.y - q * u.y), t.across[k] += turn * (q * u.x - p * v.x);
    }
    for (size_t k = 0; k < mesh.position.size(); ++k) {
        const glm::vec3& n = mesh.normal[k];
        for (glm::vec3* way : {&t.along[k], &t.across[k]}) {
            const glm::vec3 flat = *way - n * glm::dot(n, *way);
            *way                 = glm::dot(flat, flat) > 1e-20f ? glm::normalize(flat) : glm::vec3(0.0f);
        }
    }
    return t;
}

}  // namespace

BakedLight::~BakedLight() {
    for (const uint32_t texture : {Map, Lean})
        if (texture) glDeleteTextures(1, &texture);
}

std::shared_ptr<BakedLight> MakeBakedLight(const BakedScene& scene, bool holdsSunAndLamps) {
    auto light              = std::make_shared<BakedLight>();
    light->Kind             = scene.lean;
    light->HoldsSunAndLamps = holdsSunAndLamps;
    if (scene.light.empty()) return light;
    light->Width = scene.width, light->Height = scene.height;
    glGenTextures(1, &light->Map);
    glBindTexture(GL_TEXTURE_2D, light->Map);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, scene.width, scene.height, 0, GL_RGBA, GL_HALF_FLOAT, scene.light.data());
    ReadSmoothToTheEdge(GL_TEXTURE_2D);
    if (const int maps = BakedLeanMaps(scene.lean)) {
        glGenTextures(1, &light->Lean);
        glBindTexture(GL_TEXTURE_2D_ARRAY, light->Lean);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, scene.width, scene.height, maps, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        for (int i = 0; i < maps; ++i)
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, scene.width, scene.height, 1, GL_RGBA, GL_UNSIGNED_BYTE, scene.leanMaps[static_cast<size_t>(i)].data());
        ReadSmoothToTheEdge(GL_TEXTURE_2D_ARRAY);
    }
    return light;
}

std::shared_ptr<VertexArray> MakeBakedMesh(const BakedScene& scene, const BakedMesh& mesh, bool tangents) {
    const size_t       count      = mesh.position.size();
    const bool         atVertices = mesh.lightUv.empty();
    const Tangents     lie        = tangents ? TangentsOf(mesh) : Tangents{};
    std::vector<float> data;
    data.reserve(count * 16);
    const auto put = [&data](const auto& v) {
        for (int k = 0; k < v.length(); ++k) data.push_back(v[k]);
    };
    glm::vec3 low(0.0f), high(0.0f);
    for (size_t i = 0; i < count; ++i) {
        const glm::vec3& p = mesh.position[i];
        low = i ? glm::min(low, p) : p, high = i ? glm::max(high, p) : p;
        put(p), put(mesh.normal[i]);
        put(mesh.uv.empty() ? glm::vec2(0.0f) : mesh.uv[i]);
        put(tangents ? lie.along[i] : glm::vec3(0.0f)), put(tangents ? lie.across[i] : glm::vec3(0.0f));
        put(atVertices ? glm::vec2(kLightAtVertices) : mesh.lightUv[i]);
    }
    auto array  = std::make_shared<VertexArray>();
    auto buffer = std::make_shared<VertexBuffer>(data.data(), static_cast<uint32_t>(data.size() * sizeof(float)));
    buffer->SetLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}, {ShaderDataType::Float2, "a_TexCoord"},
                       {ShaderDataType::Float3, "a_Tangent"}, {ShaderDataType::Float3, "a_Bitangent"}, {ShaderDataType::Float2, "a_LightUV"}});
    array->AddVertexBuffer(buffer);
    if (atVertices) {
        const auto add = [&array](const std::vector<glm::vec4>& values, const char* name) {
            auto own = std::make_shared<VertexBuffer>(values.data(), static_cast<uint32_t>(values.size() * sizeof(glm::vec4)));
            own->SetLayout({{ShaderDataType::Float4, name}});
            array->AddVertexBuffer(own);
        };
        std::vector<glm::vec4> values(count);
        for (size_t i = 0; i < count; ++i) values[i] = glm::unpackHalf(mesh.vertexLight[i]);
        add(values, "a_BakedLight");
        for (int k = 0; k < BakedLeanMaps(scene.lean); ++k) {
            for (size_t i = 0; i < count; ++i) values[i] = glm::vec4(mesh.vertexLean[static_cast<size_t>(k)][i]) / 255.0f;
            add(values, "a_BakedLean");
        }
    }
    array->SetIndexBuffer(std::make_shared<IndexBuffer>(mesh.index.data(), static_cast<uint32_t>(mesh.index.size())));
    array->SetLocalBounds(low, high);
    return array;
}

void PutBakedLight(TextureMaterial& material, std::shared_ptr<const BakedLight> light) {
    material.Lightmap = 0;
    material.Baked    = std::move(light);
}

}  // namespace se
