#pragma once
/**
 * Surfaces - Per-object PBR surfaces for code-built meshes.
 *
 * Entities with a textured surface skip instancing and are submitted one by one with their
 * own base colour, metallic, roughness and emissive values. A 1x1 albedo texture of the
 * surface colour makes any MeshRenderComponent eligible for that path.
 */

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#include "../core/DuelMath.h"
#include "engine/ecs/Entity.h"

namespace se {
class Scene;
class Material;
class Texture;
class VertexArray;
struct TextureMaterial;
}  // namespace se

namespace SwordDuel {

struct SurfaceDesc {
    glm::vec3 color{0.7f};
    float     metallic  = 0.0f;
    float     roughness = 0.6f;
    glm::vec3 emissive{0.0f};
};

class Surfaces {
   public:
    void Init();
    void Shutdown();

    std::shared_ptr<se::TextureMaterial> Make(const SurfaceDesc& desc) const;
    se::Entity Spawn(se::Scene& scene, const std::string& name, const std::shared_ptr<se::VertexArray>& mesh,
                     const SurfaceDesc& desc, bool castShadows = true) const;


   private:
    std::shared_ptr<se::Texture> ColorTexture(const glm::vec3& linearColor) const;

    std::shared_ptr<se::Material> material_;
    // The textured path samples albedo instead of BaseColor, so each colour is a 1x1 texture.
    mutable std::unordered_map<uint32_t, std::shared_ptr<se::Texture>> colorTextures_;
};

// Overwrites the world matrix of a spawned entity (call after Scene::OnUpdate).
void SetWorldMatrix(se::Entity entity, const glm::mat4& world);
void SetVisible(se::Entity entity, bool visible);

}  // namespace SwordDuel
