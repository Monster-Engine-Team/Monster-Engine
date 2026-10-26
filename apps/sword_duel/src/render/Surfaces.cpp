// TextureMaterial is the per-object PBR path RenderSystem still consumes for MeshRenderComponent.
#pragma warning(disable : 4996)

#include "Surfaces.h"

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/MaterialManager.h"

namespace SwordDuel {

void Surfaces::Init() { material_ = se::MaterialManager::GetDefaultMaterial(); }

void Surfaces::Shutdown() {
    material_.reset();
    colorTextures_.clear();
}

std::shared_ptr<se::Texture> Surfaces::ColorTexture(const glm::vec3& linear) const {
    // The shader decodes albedo with pow(2.2), so store the colour gamma-encoded.
    uint8_t rgb[3];
    for (int i = 0; i < 3; ++i) {
        float encoded = std::pow(std::clamp(linear[i], 0.0f, 1.0f), 1.0f / 2.2f);
        rgb[i]        = static_cast<uint8_t>(std::round(encoded * 255.0f));
    }
    uint32_t key = (uint32_t(rgb[0]) << 16) | (uint32_t(rgb[1]) << 8) | rgb[2];
    auto     it  = colorTextures_.find(key);
    if (it != colorTextures_.end()) return it->second;
    const uint8_t pixel[4] = {rgb[0], rgb[1], rgb[2], 255};
    auto texture = se::Texture::CreateFromMemory(pixel, 1, 1, 4, "sword_duel_color");
    colorTextures_[key] = texture;
    return texture;
}

std::shared_ptr<se::TextureMaterial> Surfaces::Make(const SurfaceDesc& desc) const {
    auto tm             = std::make_shared<se::TextureMaterial>();
    tm->Albedo          = ColorTexture(desc.color);
    tm->BaseColor       = glm::vec4(desc.color, 1.0f);
    tm->MetallicFactor  = desc.metallic;
    tm->RoughnessFactor = desc.roughness;
    tm->EmissiveColor   = desc.emissive;
    return tm;
}

se::Entity Surfaces::Spawn(se::Scene& scene, const std::string& name, const std::shared_ptr<se::VertexArray>& mesh,
                           const SurfaceDesc& desc, bool castShadows) const {
    se::Entity entity = scene.CreateEntity(name);
    auto&      render = entity.AddComponent<se::MeshRenderComponent>(mesh, material_);
    render.customTextureMaterial = Make(desc);
    render.Color                 = glm::vec4(desc.color, 1.0f);
    render.CastShadows           = castShadows;
    render.EmissiveColor         = desc.emissive;
    render.EmissiveFactor        = glm::length(desc.emissive) > 0.0f ? 1.0f : 0.0f;
    render.Metallic              = desc.metallic;
    render.Roughness             = desc.roughness;
    render.UseCustomPBR          = true;
    return entity;
}

void SetWorldMatrix(se::Entity entity, const glm::mat4& world) {
    if (!entity.IsValid()) return;
    entity.GetComponent<se::TransformComponent>().WorldMatrix = world;
}

void SetVisible(se::Entity entity, bool visible) {
    if (!entity.IsValid()) return;
    entity.GetComponent<se::MeshRenderComponent>().IsVisible = visible;
}

}  // namespace SwordDuel
