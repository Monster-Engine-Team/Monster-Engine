#pragma once
/**
 * RenderSystem.h - Hands a scene to the SceneRenderer, once a frame.
 *
 * Meshes that share their vertices, material and how they are lit are gathered into one instanced draw. Meshes with
 * textures of their own and the parts of models are submitted one by one. Characters (RenderSystemSkinned.cpp) are
 * submitted for the shadow maps first and drawn in colour once those maps are there.
 */
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm.hpp>

#include "engine/Camera.h"
#include "engine/ecs/FarPlants.h"
#include "engine/ecs/StillModels.h"
#include "engine/renderer/InstancedMesh.h"

namespace se {

class Material;
class Scene;
class SceneRenderer;
class Shader;
class SkinnedMesh;
class SubMesh;
class VertexArray;
struct AnimatorComponent;
struct MeshRenderComponent;
struct TextureMaterial;

// What the levels of detail are chosen by: the eye, and how tall the view is in radians and in pixels.
struct LodView {
    glm::vec3 Eye{0.0f};
    float     Fov    = 1.0f;
    float     Height = 1080.0f;
};

// What meshes must have in common to be drawn as copies of one another.
struct InstanceBatchKey {
    const VertexArray* va              = nullptr;
    const Material*    mat             = nullptr;
    bool               castsShadows    = true;
    bool               receivesShadows = true;
    glm::vec3          emission{0.0f};  // colour by strength

    bool operator==(const InstanceBatchKey& other) const = default;
};

struct InstanceBatchKeyHash {
    size_t operator()(const InstanceBatchKey& key) const;
};

class RenderSystem {
   public:
    static void Init();
    static void Shutdown();
    static void Render(Scene& scene, const Camera& camera, float aspectRatio);

    // The models drawn as impostors far away.
    static FarPlants& Far() { return far_; }

    static uint32_t GetLastBatchCount() { return lastBatchCount_; }
    static uint32_t GetLastInstancedObjects() { return lastInstancedObjects_; }

   private:
    RenderSystem() = delete;

    // Copies of one mesh. Holds the mesh and the material: no other can come to have the address its key knows them by.
    struct Batch {
        std::shared_ptr<VertexArray>   va;
        std::shared_ptr<Material>      material;
        std::vector<InstanceData>      copies;  // this frame's, until they are submitted
        std::shared_ptr<InstancedMesh> mesh;
        uint32_t                       idle = 0;  // frames with no copies
    };
    static constexpr uint32_t kBatchKept   = 300;  // frames
    static constexpr uint32_t kLeastCopies = 64;   // a batch's buffer has room for
    static constexpr size_t   kMostBones   = 256;

    static void SetSun(Scene& scene, SceneRenderer& renderer);
    static void SubmitMeshes(Scene& scene, SceneRenderer& renderer, const LodView& view);
    static void SubmitModels(Scene& scene, SceneRenderer& renderer, const LodView& view);
    static void SubmitModel(SceneRenderer& renderer, const StillModels::Seen& seen, const AnimatorComponent* animator, StillModels::LastLooks& lastLook);
    static void SubmitBatches(SceneRenderer& renderer);
    static void SubmitSkinned(Scene& scene, SceneRenderer& renderer);
    static int  SubmitCaster(SceneRenderer& renderer, const SkinnedMesh& mesh, int level, const glm::mat4& world, const AnimatorComponent* animator);
    static void DrawSkinned(Scene& scene, const Camera& camera, SceneRenderer& renderer, const LodView& view);
    static void SetBones(const Shader& shader, const std::vector<glm::mat4>& bones);
    static void SetSubmeshLook(Shader& shader, const SubMesh& submesh);
    // A mesh drawn by itself with the model shader (SceneRenderer::DebugAsksModelShader), a look for each colour.
    static void SubmitForDebug(SceneRenderer& renderer, const MeshRenderComponent& mesh, const glm::mat4& world);

    static void EnsureInstancedMaterial();
    static void EnsureModelMaterial();
    static void EnsureSkinnedMaterial();

    static bool                      initialized_;
    static bool                      sunFromScene_;  // the renderer has the directional light of a scene
    static uint32_t                  lastBatchCount_, lastInstancedObjects_, skipped_;
    static std::shared_ptr<Material> instancedMaterial_, modelMaterial_, skinnedMaterial_;
    static std::unordered_map<InstanceBatchKey, Batch, InstanceBatchKeyHash> batches_;
    static std::unordered_map<uint32_t, std::shared_ptr<TextureMaterial>>    debugLooks_;
    static StillModels                                                       still_;
    static FarPlants                                                         far_;
};

}  // namespace se
