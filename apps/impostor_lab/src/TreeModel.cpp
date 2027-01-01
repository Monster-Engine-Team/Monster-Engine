#include "TreeModel.h"

#include <algorithm>
#include <filesystem>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/Texture.h"
#include "engine/resources/AssimpModelLoader.h"

namespace lab {

namespace {

constexpr float kLeafCutoff = 0.5f;

std::string AlphaPictureOf(const std::string& colour) {
    std::string  name = colour;
    const size_t at   = name.rfind("_diff_");
    if (at == std::string::npos) return "";
    name.replace(at, 6, "_alpha_");
    return std::filesystem::exists(name) ? name : "";
}

std::shared_ptr<se::TextureMaterial> LookOf(const se::MaterialData& from) {
    auto look             = std::make_shared<se::TextureMaterial>();
    look->BaseColor       = from.DiffuseColor;
    look->RoughnessFactor = from.Roughness;
    look->MetallicFactor  = from.Metallic;
    look->SpecularWeight  = from.SpecularWeight;
    look->AlphaCutoff     = from.AlphaCutoff;
    const std::string alpha = AlphaPictureOf(from.DiffuseTexturePath);
    if (!alpha.empty()) {
        look->Albedo      = se::Texture::CreateCutout(from.DiffuseTexturePath, alpha, kLeafCutoff);
        look->AlphaCutoff = kLeafCutoff;
    } else if (!from.DiffuseTexturePath.empty()) {
        look->Albedo = se::Texture::Create(from.DiffuseTexturePath);
    }
    if (!from.NormalTexturePath.empty()) look->Normal = se::Texture::Create(from.NormalTexturePath);
    if (!from.PackedTexturePath.empty()) look->Packed = se::Texture::Create(from.PackedTexturePath);
    if (from.Leaf || !alpha.empty()) look->TwoSided = true, look->Translucency = se::TextureMaterial::kLeafTranslucency;
    return look;
}

std::shared_ptr<se::VertexArray> MeshOf(const se::SubMeshData& from) {
    using se::ShaderDataType;
    auto vertices = std::make_shared<se::VertexBuffer>(from.Vertices.data(), static_cast<uint32_t>(from.Vertices.size() * sizeof(se::ModelVertex)));
    vertices->SetLayout(se::BufferLayout({{ShaderDataType::Float3, "a_Position"},
                                          {ShaderDataType::Float3, "a_Normal"},
                                          {ShaderDataType::Float2, "a_TexCoord"},
                                          {ShaderDataType::Float3, "a_Tangent"},
                                          {ShaderDataType::Float3, "a_Bitangent"}}));
    auto mesh = std::make_shared<se::VertexArray>();
    mesh->AddVertexBuffer(vertices);
    mesh->SetIndexBuffer(std::make_shared<se::IndexBuffer>(from.Indices.data(), static_cast<uint32_t>(from.Indices.size())));
    glm::vec3 lo = from.Vertices.front().Position, hi = lo;
    for (const se::ModelVertex& v : from.Vertices) lo = glm::min(lo, v.Position), hi = glm::max(hi, v.Position);
    mesh->SetLocalBounds(lo, hi);
    mesh->Unbind();
    return mesh;
}

}  // namespace

bool TreeModel::Load(const std::string& file, std::string& why) {
    if (!std::filesystem::exists(file)) return why = "file not found", false;
    const std::unique_ptr<se::ModelData> model = se::AssimpModelLoader().Load(file);
    if (!model || !model->IsValid()) return why = "not a model that can be read", false;

    std::vector<std::shared_ptr<se::TextureMaterial>> looks;
    for (const se::MaterialData& m : model->Materials) looks.push_back(LookOf(m));
    center = model->Bounds.GetCenter();
    foot   = model->Bounds.Min.y;
    for (const se::SubMeshData& mesh : model->SubMeshes) {
        if (mesh.Vertices.empty() || mesh.Indices.empty()) continue;
        for (const se::ModelVertex& v : mesh.Vertices) radius = std::max(radius, glm::length(v.Position - center));
        triangles += mesh.Indices.size() / 3;
        const bool painted = mesh.MaterialIndex >= 0 && mesh.MaterialIndex < static_cast<int>(looks.size());
        parts.push_back({MeshOf(mesh), painted ? looks[static_cast<size_t>(mesh.MaterialIndex)] : std::make_shared<se::TextureMaterial>()});
    }
    if (!(radius > 0.0f)) return why = "it has no size", false;
    se::Texture::FinishLoads();
    return true;
}

}  // namespace lab
