#include "engine/resources/ModelManager.h"
#include <glm.hpp>

#include <cstdlib>
#include <filesystem>

#include <glad/glad.h>
#include <glm.hpp>
#include "engine/Log.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/MaterialInstance.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/AssimpModelLoader.h"
#include "engine/resources/MaterialLibrary.h"
#include "engine/resources/Model.h"
#include "engine/resources/ModelData.h"
#include "engine/resources/SubMesh.h"
#include "engine/resources/TextureManager.h"

namespace se {

std::unique_ptr<IModelLoader> ModelManager::loader_;
std::unordered_map<std::string, std::shared_ptr<Model>> ModelManager::cache_;
bool ModelManager::initialized_ = false;

void ModelManager::Init() {
    if (initialized_) {
        SE_LOG_WARN("ModelManager already initialized");
        return;
    }

    SE_LOG_INFO("Initializing ModelManager");
    loader_ = std::make_unique<AssimpModelLoader>();
    cache_.clear();
    initialized_ = true;
}

void ModelManager::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down ModelManager");
    ClearCache();
    loader_.reset();
    initialized_ = false;
}

std::shared_ptr<Model> ModelManager::Load(const std::string& path) {
    if (!initialized_) {
        SE_LOG_ERROR("ModelManager not initialized!");
        return nullptr;
    }

    std::filesystem::path filePath(path);
    std::string name = filePath.stem().string();

    auto it = cache_.find(name);
    if (it != cache_.end()) {
        SE_LOG_INFO("ModelManager: Model '{}' found in cache", name);
        return it->second;
    }

    SE_LOG_INFO("ModelManager: Loading model from '{}'", path);

    auto modelData = loader_->Load(path);
    if (!modelData || !modelData->IsValid()) {
        SE_LOG_ERROR("ModelManager: Failed to load model from '{}'", path);
        return nullptr;
    }

    auto model = CreateModelFromData(*modelData);
    if (!model) {
        SE_LOG_ERROR("ModelManager: Failed to create GPU resources for model '{}'", name);
        return nullptr;
    }

    cache_[name] = model;
    SE_LOG_INFO("ModelManager: Model '{}' loaded and cached", name);

    return model;
}

std::shared_ptr<Model> ModelManager::Get(const std::string& name) {
    auto it = cache_.find(name);
    if (it != cache_.end()) {
        return it->second;
    }
    return nullptr;
}

bool ModelManager::Has(const std::string& name) {
    return cache_.find(name) != cache_.end();
}

void ModelManager::Unload(const std::string& name) {
    auto it = cache_.find(name);
    if (it != cache_.end()) {
        SE_LOG_INFO("ModelManager: Unloading model '{}'", name);
        cache_.erase(it);
    }
}

void ModelManager::ClearCache() {
    SE_LOG_INFO("ModelManager: Clearing cache ({} models)", cache_.size());
    cache_.clear();
}

// PBR Vertex layout matching model.vert shader:
// layout(location = 0) in vec3 a_Position;
// layout(location = 1) in vec3 a_Normal;
// layout(location = 2) in vec2 a_TexCoord;
// layout(location = 3) in vec3 a_Tangent;
// layout(location = 4) in vec3 a_Bitangent;
struct PBRVertex {
    glm::vec3 Position;
    glm::vec3 Normal;
    glm::vec2 TexCoord;
    glm::vec3 Tangent;
    glm::vec3 Bitangent;
};

static std::shared_ptr<Texture> White() {
    constexpr uint8_t pixel[4] = {255, 255, 255, 255};
    return Texture::CreateFromMemory(pixel, 1, 1, 4, "white");
}

static bool LeafLight() {
    static const bool on = [] {
        const char* set = std::getenv("SE_LEAF_LIGHT");
        return !(set && std::string(set) == "0");
    }();
    return on;
}

static bool UsedMips() {
    static const bool on = [] {
        const char* set = std::getenv("SE_USED_MIPS");
        return !(set && std::string(set) == "0");
    }();
    return on;
}

// What the model's parts show of a leaf material's pictures; null for any other material.
static std::shared_ptr<const UsedTexels> LeafTexels(const ModelData& data, int material) {
    if (!data.Materials[material].Leaf || !UsedMips()) return nullptr;
    auto used = std::make_shared<UsedTexels>();
    for (const auto& part : data.SubMeshes) {
        if (part.MaterialIndex != material) continue;
        for (size_t i = 0; i + 2 < part.Indices.size(); i += 3) {
            const auto &a = part.Vertices[part.Indices[i]], &b = part.Vertices[part.Indices[i + 1]], &c = part.Vertices[part.Indices[i + 2]];
            used->Add(a.TexCoord, b.TexCoord, c.TexCoord, 0.5f * glm::length(glm::cross(b.Position - a.Position, c.Position - a.Position)));
        }
    }
    return used;
}

std::shared_ptr<TextureMaterial> ModelManager::CreateTextureMaterial(const MaterialData& matData, const std::shared_ptr<const UsedTexels>& used) {
    const auto load = [&](const std::string& path, bool light) { return used ? TextureManager::LoadUsed(path, used, light) : TextureManager::Load(path); };
    auto texMat = std::make_shared<TextureMaterial>();
    
    texMat->BaseColor = matData.DiffuseColor;
    texMat->AlphaCutoff = matData.AlphaCutoff;
    texMat->SpecularWeight = matData.SpecularWeight;
    texMat->MetallicFactor = matData.Metallic;
    texMat->RoughnessFactor = matData.Roughness;
    texMat->Shininess = matData.Shininess;
    texMat->Glass = matData.Transmission;
    if (matData.Transmission > 0.0f) texMat->GlassTint = glm::vec3(matData.DiffuseColor);
    texMat->EmissiveColor = matData.EmissiveColor;
    if (matData.Leaf && LeafLight()) texMat->TwoSided = true, texMat->Translucency = TextureMaterial::kLeafTranslucency;
    
    if (!matData.DiffuseTexturePath.empty()) {
        texMat->Albedo = load(matData.DiffuseTexturePath, true);
        if (texMat->Albedo) {
            SE_LOG_INFO("ModelManager: Loaded albedo texture '{}'", matData.DiffuseTexturePath);
        }
    }
    
    if (!matData.NormalTexturePath.empty()) {
        texMat->Normal = load(matData.NormalTexturePath, false);
        if (texMat->Normal) {
            SE_LOG_INFO("ModelManager: Loaded normal texture '{}'", matData.NormalTexturePath);
        }
    }
    
    if (!matData.SpecularTexturePath.empty()) {
        texMat->Specular = load(matData.SpecularTexturePath, false);
        if (texMat->Specular) {
            SE_LOG_INFO("ModelManager: Loaded specular texture '{}'", matData.SpecularTexturePath);
        }
    }
    
    if (!matData.AOTexturePath.empty()) {
        texMat->AO = load(matData.AOTexturePath, false);
        if (texMat->AO) {
            SE_LOG_INFO("ModelManager: Loaded AO texture '{}'", matData.AOTexturePath);
        }
    }
    
    if (!matData.EmissiveTexturePath.empty()) {
        texMat->Emissive = load(matData.EmissiveTexturePath, true);
        if (texMat->Emissive) {
            SE_LOG_INFO("ModelManager: Loaded emissive texture '{}'", matData.EmissiveTexturePath);
        }
    }
    
    if (!matData.RoughnessTexturePath.empty()) {
        texMat->Roughness = load(matData.RoughnessTexturePath, false);
        if (texMat->Roughness) {
            SE_LOG_INFO("ModelManager: Loaded roughness texture '{}'", matData.RoughnessTexturePath);
        }
    }
    
    if (!matData.MetallicTexturePath.empty()) {
        texMat->Metallic = load(matData.MetallicTexturePath, false);
        if (texMat->Metallic) {
            SE_LOG_INFO("ModelManager: Loaded metallic texture '{}'", matData.MetallicTexturePath);
        }
    }

    if (!matData.PackedTexturePath.empty()) {
        texMat->Packed = load(matData.PackedTexturePath, false);
        if (!texMat->AO) texMat->AO = White();  // (its red is occlusion only where the file says so)
    }
    
    return texMat;
}

std::shared_ptr<Model> ModelManager::CreateModelFromData(const ModelData& data) {
    auto model = std::make_shared<Model>(data.Name);
    model->SetBoundingBox(data.Bounds);
    auto parts = std::make_shared<VertexArray::ClusterParts>();

    for (const auto& submeshData : data.SubMeshes) {
        if (submeshData.Vertices.empty()) {
            SE_LOG_WARN("ModelManager: Skipping empty submesh '{}'", submeshData.Name);
            continue;
        }

        // Convert ModelVertex to PBRVertex (matching model.vert layout)
        std::vector<PBRVertex> vertices;
        vertices.reserve(submeshData.Vertices.size());
        
        for (const auto& v : submeshData.Vertices) {
            PBRVertex pv;
            pv.Position = v.Position;
            pv.Normal = v.Normal;
            pv.TexCoord = v.TexCoord;
            pv.Tangent = v.Tangent;
            pv.Bitangent = v.Bitangent;
            vertices.push_back(pv);
        }

        // Create VertexArray with PBR layout
        auto vertexArray = std::make_shared<VertexArray>();
        
        auto vertexBuffer = std::make_shared<VertexBuffer>(
            vertices.data(),
            static_cast<uint32_t>(vertices.size() * sizeof(PBRVertex))
        );
        vertexBuffer->SetLayout(BufferLayout({
            {ShaderDataType::Float3, "a_Position"},
            {ShaderDataType::Float3, "a_Normal"},
            {ShaderDataType::Float2, "a_TexCoord"},
            {ShaderDataType::Float3, "a_Tangent"},
            {ShaderDataType::Float3, "a_Bitangent"}
        }));
        vertexArray->AddVertexBuffer(vertexBuffer);
        
        auto indexBuffer = std::make_shared<IndexBuffer>(
            submeshData.Indices.data(),
            static_cast<uint32_t>(submeshData.Indices.size())
        );
        vertexArray->SetIndexBuffer(indexBuffer);
        {  // the box the positions lie in: what it is culled by
            glm::vec3 lo = submeshData.Vertices.front().Position, hi = lo;
            for (const auto& v : submeshData.Vertices) lo = glm::min(lo, v.Position), hi = glm::max(hi, v.Position);
            vertexArray->SetLocalBounds(lo, hi);
        }
        
        vertexArray->Unbind();

        // Create TextureMaterial from material data
        std::shared_ptr<TextureMaterial> textureMaterial = nullptr;
        if (submeshData.MaterialIndex >= 0 && 
            submeshData.MaterialIndex < static_cast<int>(data.Materials.size())) {
            textureMaterial = CreateTextureMaterial(data.Materials[submeshData.MaterialIndex], LeafTexels(data, submeshData.MaterialIndex));
        }

        // (Glass and cut-out leaves are never clusters of a plant: AutoClusters::StartPlant.)
        if (!textureMaterial || (textureMaterial->Glass <= 0.0f && textureMaterial->AlphaCutoff <= 0.0f)) {
            parts->all.push_back(vertexArray);
            vertexArray->SetParts(parts);
        }

        // Material will be set by the user/renderer
        std::shared_ptr<Material> material = nullptr;

        SubMesh submesh(vertexArray, material, submeshData.Name);
        if (textureMaterial) {
            submesh.SetTextureMaterial(textureMaterial);
            
            // Also create MaterialInstance for new system
            std::string matName = data.Name + "_" + submeshData.Name + "_mat";
            MaterialInstance* matInstance = MaterialLibrary::Get().CreateFromTextureMaterial(
                matName,
                textureMaterial->Albedo,
                textureMaterial->Normal,
                textureMaterial->Metallic,
                textureMaterial->Roughness,
                textureMaterial->AO,
                textureMaterial->Emissive
            );
            if (matInstance) {
                matInstance->SetBaseColor(textureMaterial->BaseColor);
                matInstance->SetMetallic(textureMaterial->MetallicFactor);
                matInstance->SetRoughness(textureMaterial->RoughnessFactor);
                submesh.SetMaterialInstance(matInstance);
                SE_LOG_INFO("ModelManager: Created MaterialInstance '{}'", matName);
            }
        }
        model->AddSubMesh(std::move(submesh));

        SE_LOG_INFO("ModelManager: Created submesh '{}' with {} vertices, {} indices",
                    submeshData.Name, vertices.size(), submeshData.Indices.size());
    }

    return model;
}

}  // namespace se
