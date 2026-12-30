#include "engine/ecs/RenderSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <glad/glad.h>
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/core/ServiceLocator.h"
#include "engine/core/Time.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/ecs/SkySystem.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/InstancedMesh.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/MaterialInstance.h"
#include "engine/renderer/PBRMaterial.h"
#include "engine/renderer/PreExposure.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/Model.h"
#include "engine/resources/ModelData.h"

namespace se {

bool                             RenderSystem::initialized_ = false;
bool                             RenderSystem::sunFromScene_ = false;
RenderSystem::InstanceBatchMap   RenderSystem::instanceBatches_;
RenderSystem::InstancedMeshCache RenderSystem::instancedMeshCache_;
uint32_t                         RenderSystem::lastBatchCount_       = 0;
uint32_t                         RenderSystem::lastInstancedObjects_ = 0;
std::shared_ptr<Material>        RenderSystem::instancedMaterial_    = nullptr;
std::shared_ptr<Material>        RenderSystem::modelMaterial_        = nullptr;
std::unordered_map<uint32_t, std::shared_ptr<TextureMaterial>> RenderSystem::debugLooks_;
std::shared_ptr<Material>        RenderSystem::skinnedMaterial_      = nullptr;
std::array<int, RenderSystem::MAX_BONES> RenderSystem::boneUniformLocations_ = {};
bool                             RenderSystem::boneLocationsInitialized_ = false;
uint32_t                         RenderSystem::boneUniformShaderID_ = 0;
std::unordered_map<InstanceBatchKey, size_t, InstanceBatchKeyHash> RenderSystem::lastFrameInstanceCounts_;
RenderSystem::BatchResourcesCache RenderSystem::batchResources_;

void RenderSystem::InitBoneUniformLocations(Shader* shader) {
    if (!shader) return;
    
    // Re-initialize if shader changed (e.g., after resize/recreation)
    uint32_t currentShaderID = shader->getID();
    if (boneLocationsInitialized_ && currentShaderID == boneUniformShaderID_) {
        return;
    }
    
    char uniformName[64];
    for (size_t i = 0; i < MAX_BONES; ++i) {
        snprintf(uniformName, sizeof(uniformName), "uBoneMatrices[%zu]", i);
        boneUniformLocations_[i] = shader->getUniformLocation(uniformName);
    }
    boneUniformShaderID_ = currentShaderID;
    boneLocationsInitialized_ = true;
}

void RenderSystem::EnsureInstancedMaterial() {
    if (instancedMaterial_) return;

    namespace fs = std::filesystem;

    fs::path vertPath = ResolveAsset("assets/shaders/core/instanced.vert");
    fs::path fragPath = ResolveAsset("assets/shaders/core/instanced.frag");

    if (!fs::exists(vertPath) || !fs::exists(fragPath)) {
        SE_LOG_ERROR("Instanced shaders not found at: {}", vertPath.string());
        return;
    }

    auto shader = MaterialManager::GetShader("InstancedShader", vertPath, fragPath);
    if (!shader) {
        SE_LOG_ERROR("Failed to load instanced shader");
        return;
    }

    instancedMaterial_ = MaterialManager::CreateMaterial(shader);
    if (!instancedMaterial_) {
        SE_LOG_ERROR("Failed to create instanced material");
        return;
    }
    instancedMaterial_->SetFloat("uSpecularStrength", 0.5f);
    SE_LOG_INFO("Created instanced material with shader: {}", vertPath.string());
}

void RenderSystem::EnsureModelMaterial() {
    if (modelMaterial_) return;

    namespace fs = std::filesystem;

    fs::path vertPath = ResolveAsset("assets/shaders/core/model.vert");
    fs::path fragPath = ResolveAsset("assets/shaders/core/model.frag");

    if (!fs::exists(vertPath) || !fs::exists(fragPath)) {
        SE_LOG_ERROR("Model shaders not found at: {}", vertPath.string());
        return;
    }

    auto shader = MaterialManager::GetShader("ModelShader", vertPath, fragPath);
    if (!shader) {
        SE_LOG_ERROR("Failed to load model shader");
        return;
    }

    modelMaterial_ = MaterialManager::CreateMaterial(shader);
    if (!modelMaterial_) {
        SE_LOG_ERROR("Failed to create model material");
        return;
    }
    
    SE_LOG_INFO("Created model material with shader: {}", vertPath.string());
}

void RenderSystem::EnsureSkinnedMaterial() {
    if (skinnedMaterial_) return;

    namespace fs = std::filesystem;

    fs::path vertPath = ResolveAsset("assets/shaders/core/skinned_model.vert");
    fs::path fragPath = ResolveAsset("assets/shaders/core/skinned_model.frag");

    if (!fs::exists(vertPath) || !fs::exists(fragPath)) {
        SE_LOG_ERROR("Skinned model shaders not found at: {}", vertPath.string());
        return;
    }

    auto shader = MaterialManager::GetShader("SkinnedModelShader", vertPath, fragPath);
    if (!shader) {
        SE_LOG_ERROR("Failed to load skinned model shader");
        return;
    }

    skinnedMaterial_ = MaterialManager::CreateMaterial(shader);
    if (!skinnedMaterial_) {
        SE_LOG_ERROR("Failed to create skinned model material");
        return;
    }
    
    SE_LOG_INFO("Created skinned model material with shader: {}", vertPath.string());
}

void RenderSystem::SubmitForDebug(SceneRenderer& renderer, const MeshRenderComponent& mesh, const glm::mat4& world) {
    EnsureModelMaterial();
    if (!modelMaterial_) return;
    const auto& c    = mesh.Color;
    auto&       look = debugLooks_[glm::packUnorm4x8(glm::vec4(c.r, c.g, c.b, c.a))];
    if (!look) {
        look            = std::make_shared<TextureMaterial>();
        look->BaseColor = glm::vec4(c.r, c.g, c.b, c.a);
    }
    renderer.Submit(mesh.vertex_array, modelMaterial_, world, mesh.CastShadows, mesh.ReceiveShadows, 1.0f, look, mesh.EmissiveColor, mesh.EmissiveFactor);
}

void RenderSystem::Init() {
    if (initialized_) {
        SE_LOG_WARN("RenderSystem already initialized");
        return;
    }

    SE_LOG_INFO("Initializing RenderSystem with automatic instancing");
    initialized_ = true;
}

void RenderSystem::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down RenderSystem");
    SkySystem::Shutdown();
    instanceBatches_.clear();
    instancedMeshCache_.clear();
    instancedMaterial_.reset();
    modelMaterial_.reset();
    debugLooks_.clear();
    initialized_ = false;
}

namespace {
// How big one unit of a character's bind pose is in the world: the bones carry it from the units it
// was made in (often a centimetre) to the character's, and its levels of detail's errors are in those.
float LodUnit(const glm::mat4& world, const AnimatorComponent* animator) {
    glm::mat4 m = world;
    if (animator && animator->HasBones() && !animator->GetBoneMatrices().empty()) m = world * animator->GetBoneMatrices()[0];
    return std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])), 1e-6f});
}
}  // namespace

void RenderSystem::Render(Scene& scene, const Camera& camera, float aspectRatio) {
    if (!initialized_) {
        SE_LOG_ERROR("RenderSystem not initialized!");
        return;
    }

    if (!ServiceLocator::Get().HasSceneRenderer()) {
        SE_LOG_ERROR("SceneRenderer not available in ServiceLocator!");
        return;
    }
    SceneRenderer& sceneRenderer = ServiceLocator::Get().GetSceneRenderer();

    // Configure lighting from scene entities (only if entities exist)
    bool lit       = false;
    auto lightView = scene.GetAllEntitiesWith<TransformComponent, DirectionalLightComponent>();
    for (auto entity : lightView) {
        auto& transform = lightView.get<TransformComponent>(entity);
        auto& light     = lightView.get<DirectionalLightComponent>(entity);

        if (!light.Enabled) continue;

        glm::vec3 direction = -transform.GetForward();
        if (glm::length(direction) <= 0.0f) { direction = glm::vec3(0.0f, -1.0f, 0.0f); }

        SceneRenderer::DirectionalLightData lightData;
        lightData.Direction   = glm::normalize(direction);
        lightData.Position    = transform.Position;
        lightData.Color       = light.Color;
        lightData.Intensity   = glm::max(light.Intensity, 0.0f);
        lightData.CastShadows = light.CastShadows;
        lightData.Active      = true;
        sceneRenderer.SetDirectionalLight(lightData);
        lit = true;
        break;  // Only use first enabled light
    }
    // The sun of the scene drawn before does not stay; one that code gave the renderer does.
    if (sunFromScene_ && !lit) sceneRenderer.ClearDirectionalLight();
    sunFromScene_ = lit;
    SkySystem::Apply(scene, sceneRenderer);

    // Begin frame rendering (binds HDR FBO if post-process is enabled)
    sceneRenderer.BeginFrame();
    
    // Begin scene rendering
    glm::mat4 projection = camera.getProjectionMatrix(aspectRatio);
    sceneRenderer.BeginScene(camera, projection);

    // An emission that changes leaves a batch behind for each value it had.
    std::erase_if(instanceBatches_, [](const auto& batch) {
        const bool unused = batch.second.empty() && batch.first.emission != glm::vec3(0.0f);
        if (unused) {
            instancedMeshCache_.erase(batch.first);
            lastFrameInstanceCounts_.erase(batch.first);
        }
        return unused;
    });
    for (auto& [key, instances] : instanceBatches_) {
        // Reserve based on last frame's count to minimize reallocations
        auto lastIt = lastFrameInstanceCounts_.find(key);
        if (lastIt != lastFrameInstanceCounts_.end() && lastIt->second > 0) {
            instances.reserve(lastIt->second);
        }
        instances.clear();
    }
    
    // Clear batch resources cache (will be re-populated during grouping)
    batchResources_.clear();

    // Get all entities with TransformComponent and MeshRenderComponent
    SE_PROFILE_SCOPE_COLOR("RenderSystem::MeshRender", ProfilerColors::Turquoise);
    auto view = scene.GetAllEntitiesWith<TransformComponent, MeshRenderComponent>();

    int skippedCount = 0;

    // What the levels of detail are chosen by: the eye, how tall the view is in radians and in pixels.
    const glm::vec3 lodEye = glm::vec3(glm::inverse(camera.getViewMatrix())[3]);
    const float     lodFov = 2.0f * std::atan(1.0f / std::max(std::abs(projection[1][1]), 1e-4f));
    GLint           lodViewport[4] = {0, 0, 1920, 1080};
    glGetIntegerv(GL_VIEWPORT, lodViewport);
    const float     lodHeight = static_cast<float>(std::max(lodViewport[3], 240));
    AutoLodStats&   lodStats  = AutoLod::Stats();
    lodStats = AutoLodStats{};
    // The mesh of a component as it is drawn this frame: itself, or a coarser level of it.
    auto lodOf = [&](MeshRenderComponent& meshRender, const glm::mat4& world) -> const std::shared_ptr<VertexArray>& {
        const std::shared_ptr<VertexArray>& whole = meshRender.vertex_array;
        // (Made cluster geometry, or still to be: the whole mesh, its detail chosen cluster by cluster.)
        if (whole->Lods().empty() || AutoClusters::Wanted(*whole)) return whole;
        float       scale = 1.0f;
        const float dist  = AutoLod::Distance(*whole, world, lodEye, &scale);
        const std::shared_ptr<VertexArray>& drawn = AutoLod::Pick(whole, dist, scale, lodFov, lodHeight, &meshRender.LodLevel);
        if (whole->GetIndexBuffer() && drawn->GetIndexBuffer()) {
            lodStats.Full  += whole->GetIndexBuffer()->GetCount() / 3;
            lodStats.Drawn += drawn->GetIndexBuffer()->GetCount() / 3;
        }
        if (drawn != whole) ++lodStats.Coarser;
        return drawn;
    };

    // Group entities by (VertexArray, Material) for instancing
    // Entities with customTextureMaterial are stored separately for individual rendering
    struct TexturedMeshData {
        TransformComponent* transform;
        MeshRenderComponent* meshRender;
    };
    std::vector<TexturedMeshData> texturedMeshes;
    const bool modelShaderAsked = sceneRenderer.DebugAsksModelShader();
    
    for (auto entity : view) {
        auto& transform  = view.get<TransformComponent>(entity);
        auto& meshRender = view.get<MeshRenderComponent>(entity);

        if (!meshRender.IsVisible) {
            skippedCount++;
            continue;
        }

        if (!meshRender.vertex_array || !meshRender.material) {
            skippedCount++;
            continue;
        }

        // Check if this mesh has custom textures - render individually instead of batching
        if (meshRender.customTextureMaterial && meshRender.customTextureMaterial->HasAnyTexture()) {
            texturedMeshes.push_back({&transform, &meshRender});
            continue;
        }

        if (modelShaderAsked) {
            SubmitForDebug(sceneRenderer, meshRender, transform.WorldMatrix);
            continue;
        }

        // All MeshRenderComponent entities without custom textures use instanced batching
        // Color is stored in InstanceData, what else differs makes another batch
        const std::shared_ptr<VertexArray>& drawnArray = lodOf(meshRender, transform.WorldMatrix);
        InstanceBatchKey key{drawnArray.get(), meshRender.material.get(), meshRender.CastShadows,
                             meshRender.ReceiveShadows, meshRender.EmissiveColor * meshRender.EmissiveFactor};

        // Cache shared_ptrs and properties on first encounter for this batch
        if (batchResources_.find(key) == batchResources_.end()) {
            batchResources_[key] = BatchResources{
                drawnArray,
                meshRender.material
            };
        }

        InstanceData instanceData;
        instanceData.Transform = transform.WorldMatrix;
        // Always pass the component color - shader uses uBaseColor if this is white (1,1,1)
        instanceData.Color = meshRender.Color;

        instanceBatches_[key].push_back(instanceData);
    }
    
    // Render textured primitives (entities with customTextureMaterial) individually
    // These are submitted to SceneRenderer and rendered with model.frag which handles textures
    // Note: This requires primitives to have compatible vertex layout with model.vert
    EnsureModelMaterial();
    if (modelMaterial_ && !texturedMeshes.empty()) {
        for (const auto& data : texturedMeshes) {
            auto& transform = *data.transform;
            auto& meshRender = *data.meshRender;
            auto texMat = meshRender.customTextureMaterial;
            
            // Submit to scene renderer - it will handle texture binding and uniforms
            sceneRenderer.Submit(lodOf(meshRender, transform.WorldMatrix), modelMaterial_, transform.WorldMatrix,
                                 meshRender.CastShadows, meshRender.ReceiveShadows, 1.0f, texMat,
                                 meshRender.EmissiveColor, meshRender.EmissiveFactor);
        }
    }


    // Process entities with ModelComponent (3D models loaded from files)
    {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::ModelRender", ProfilerColors::SunFlower);
    auto modelView = scene.GetAllEntitiesWith<TransformComponent, ModelComponent>();
    for (auto entity : modelView) {
        auto& transform = modelView.get<TransformComponent>(entity);
        auto& modelComp = modelView.get<ModelComponent>(entity);

        if (!modelComp.IsVisible || !modelComp.model) {
            skippedCount++;
            continue;
        }

        // Check if this entity also has an AnimatorComponent for skeletal animation
        bool hasAnimator = scene.GetRegistry().all_of<AnimatorComponent>(entity);
        AnimatorComponent* animComp = nullptr;
        if (hasAnimator) {
            animComp = &scene.GetRegistry().get<AnimatorComponent>(entity);
        }

        // Render each submesh of the model
        for (const auto& submesh : modelComp.model->GetSubMeshes()) {
            auto va = submesh.GetVertexArray();
            if (!va) continue;

            // Choose shader based on whether we have animation
            std::shared_ptr<Material> material;
            if (hasAnimator && animComp && animComp->HasBones()) {
                EnsureSkinnedMaterial();
                material = skinnedMaterial_;
            } else {
                material = submesh.GetMaterial();
                if (!material) {
                    EnsureModelMaterial();
                    material = modelMaterial_;
                }
            }

            if (!material) continue;

            // Bind textures from TextureMaterial if present
            auto texMat = submesh.GetTextureMaterial();
            auto shader = sceneRenderer.UnlitOr(material->GetShader());
            
            // Debug logging for texture/material status (once per frame at start)
            static int debugFrameCount = 0;
            bool shouldLog = (debugFrameCount < 5) || (debugFrameCount % 300 == 0);
            
            // (The submission carries its look, and its draw sets it: only a pose or an instance's own values are left in the shader.)
            const bool posed = hasAnimator && animComp && animComp->HasBones();
            if (shader && (posed || submesh.GetMaterialInstance())) {
                shader->bind();
                
                // Set bone matrices if animating
                if (hasAnimator && animComp && animComp->HasBones()) {
                    const auto& boneMatrices = animComp->GetBoneMatrices();
                    shader->setInt("uHasBones", boneMatrices.empty() ? 0 : 1);
                    
                    // Initialize cached uniform locations once
                    InitBoneUniformLocations(shader.get());
                    
                    // Use cached locations for fast bone matrix setting
                    for (size_t i = 0; i < boneMatrices.size() && i < MAX_BONES; ++i) {
                        shader->setMat4ByLocation(boneUniformLocations_[i], boneMatrices[i]);
                    }
                    
                    if (shouldLog) {
                        SE_LOG_INFO("RenderSystem: Rendering with {} bone matrices", boneMatrices.size());
                    }
                } else {
                    shader->setInt("uHasBones", 0);
                }
                
                // Use MaterialInstance if available (new unified system)
                auto matInstance = submesh.GetMaterialInstance();
                if (matInstance) {
                    matInstance->Bind(shader.get());
                    if (shouldLog) {
                        SE_LOG_INFO("RenderSystem: Using MaterialInstance for submesh '{}'", submesh.GetName());
                    }
                } else {
                    // Fallback to legacy TextureMaterial binding
                    int hasAlbedo = 0, hasNormal = 0, hasSpecular = 0, hasAO = 0;
                    
                    if (texMat) {
                        if (texMat->HasAlbedo()) {
                            texMat->Albedo->Bind(1);
                            hasAlbedo = 1;
                        }
                        if (texMat->HasNormal()) {
                            texMat->Normal->Bind(2);
                            hasNormal = 1;
                        }
                        if (texMat->HasSpecular()) {
                            texMat->Specular->Bind(3);
                            hasSpecular = 1;
                        }
                        if (texMat->HasAO()) {
                            texMat->AO->Bind(4);
                            hasAO = 1;
                        }
                    }
                    
                    shader->setInt("uAlbedoMap", 1);
                    shader->setInt("uNormalMap", 2);
                    shader->setInt("uSpecularMap", 3);
                    shader->setInt("uAOMap", 4);
                    
                    shader->setInt("uHasAlbedo", hasAlbedo);
                    shader->setInt("uHasNormal", hasNormal);
                    shader->setInt("uNormalFormat", 0);
                    shader->setInt("uHasSpecular", hasSpecular);
                    shader->setInt("uHasAO", hasAO);
                    
                    shader->setVec4("uBaseColor", texMat ? texMat->BaseColor : glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
                    shader->setFloat("uShininess", texMat ? texMat->Shininess : 32.0f);
                    
                    if (shouldLog && texMat) {
                        SE_LOG_INFO("RenderSystem PBR: submesh='{}' animated={} albedo={} normal={} spec={} ao={}",
                                    submesh.GetName(), hasAnimator, hasAlbedo, hasNormal, hasSpecular, hasAO);
                    }
                }
            }
            
            debugFrameCount++;

            // Submit directly to scene renderer with TextureMaterial for PBR
            sceneRenderer.Submit(va, material, transform.WorldMatrix, 
                                 modelComp.CastShadows, modelComp.ReceiveShadows, 1.0f, texMat);
        }
    }
    } // End ModelComponent scope

    // The characters, for the shadow maps and the picture's depth: submitted here with everything
    // else; drawn in colour further down, once those maps are this frame's (RenderLightPasses).
    // A mesh made cluster geometry (AutoClusters::SkinnedEnabled) is placed here instead, posed by
    // its bones, and drawn in every pass with the rest of the cluster geometry (model.vert).
    {
    const bool skinnedClusters = AutoClusters::SkinnedEnabled();
    if (skinnedClusters) EnsureModelMaterial();
    // Each pose shared by many (AnimatorComponent::sharedPose) handed over once: where it went, and
    // its root bone's matrix the copies are placed by.
    struct SharedPose {
        uint32_t  pose;
        glm::mat4 root;
    };
    static std::unordered_map<const void*, SharedPose> sharedPoses;
    sharedPoses.clear();
    auto skinnedCasters = scene.GetAllEntitiesWith<TransformComponent, SkinnedModelComponent>();
    for (auto entity : skinnedCasters) {
        auto& transform   = skinnedCasters.get<TransformComponent>(entity);
        auto& skinnedComp = skinnedCasters.get<SkinnedModelComponent>(entity);
        if (!skinnedComp.model) continue;
        skinnedComp.AsClusters.assign(skinnedComp.model->GetMeshes().size(), 0);
        if (!skinnedComp.IsVisible || (!skinnedComp.CastShadows && !skinnedClusters)) continue;
        AnimatorComponent* animComp = scene.GetRegistry().all_of<AnimatorComponent>(entity) ? &scene.GetRegistry().get<AnimatorComponent>(entity) : nullptr;
        const bool hasBones = animComp && animComp->HasBones();
        static const std::vector<glm::mat4> noBones;
        const std::vector<glm::mat4>& bones = hasBones ? animComp->GetBoneMatrices() : noBones;
        // As cluster geometry: the bind pose is in the source's own units and axes (a centimetre and
        // z up, often) and the bones carry it into the character's. The copy is placed by its root
        // bone's matrix (the bind pose to the pose, as near as the whole body goes) and the bones
        // are handed over relative to it: the clusters' bounds and errors are then about where and
        // how big the posed mesh is, which is what its levels are chosen and its copy culled by.
        glm::vec4                      sphere(0.0f);
        glm::mat4                      clusterWorld = transform.WorldMatrix;
        static std::vector<glm::mat4>  clusterBones;
        uint32_t    pose   = 0;  // (its bones handed to the cluster renderer once, for all its meshes)
        const void* shared = animComp && animComp->sharedPose ? animComp->sharedPose.get() : nullptr;
        auto        known  = shared ? sharedPoses.find(shared) : sharedPoses.end();
        glm::mat4   rootPose(1.0f);
        if (skinnedClusters && hasBones) {
            if (known != sharedPoses.end()) {
                pose = known->second.pose, rootPose = known->second.root;
            } else {
                const auto& data = skinnedComp.model->GetModelData();
                size_t      root = 0;
                if (data)
                    for (size_t b = 0; b < data->Bones.size(); ++b)
                        if (data->Bones[b].ParentIndex < 0) {
                            root = b;
                            break;
                        }
                if (root < bones.size() && std::abs(glm::determinant(glm::mat3(bones[root]))) > 1e-12f) rootPose = bones[root];
                const glm::mat4 toRoot = glm::inverse(rootPose);
                clusterBones.resize(std::min<size_t>(bones.size(), MAX_BONES));
                for (size_t b = 0; b < clusterBones.size(); ++b) clusterBones[b] = toRoot * bones[b];
            }
            clusterWorld = transform.WorldMatrix * rootPose;
            // The copy's sphere: the bind pose's box, half as wide again (an arm raised or a step out).
            const BoundingBox& box = skinnedComp.model->GetBoundingBox();
            const float        s   = std::max({glm::length(glm::vec3(clusterWorld[0])), glm::length(glm::vec3(clusterWorld[1])), glm::length(glm::vec3(clusterWorld[2]))});
            sphere = glm::vec4(glm::vec3(clusterWorld * glm::vec4(box.GetCenter(), 1.0f)), 0.75f * glm::length(box.Max - box.Min) * s);
        }
        size_t meshIndex = 0;
        skinnedComp.Commands.assign(skinnedComp.model->GetMeshes().size(), -1);
        for (const auto& mesh : skinnedComp.model->GetMeshes()) {
            // (The level its colour is drawn at below, chosen there: the same triangles cast the shadow.)
            const int level = meshIndex < skinnedComp.LodLevels.size() ? std::max(skinnedComp.LodLevels[meshIndex], 0) : 0;
            ++meshIndex;
            if (skinnedClusters && hasBones && mesh.ClusterSource()) {
                const ClusterRenderer::Look look{modelMaterial_, mesh.GetMaterial(), glm::vec3(0.0f), 0.0f, skinnedComp.ReceiveShadows};
                if (sceneRenderer.AutoClustering().PlaceSkinned(sceneRenderer.Clusters(), mesh.ClusterSource(), look, clusterWorld, clusterBones.data(),
                                                                clusterBones.size(), pose, sphere, skinnedComp.CastShadows)) {
                    skinnedComp.AsClusters[meshIndex - 1] = 1;
                    continue;
                }
            }
            if (!skinnedComp.CastShadows) continue;
            uint32_t  counts[16];
            const int levels = std::clamp(mesh.LodCount(), 1, 16);
            for (int i = 0; i < levels; ++i) counts[i] = mesh.GetIndexCount(i);
            const int command                   = sceneRenderer.AddFigure(transform.WorldMatrix, counts, levels);
            skinnedComp.Commands[meshIndex - 1] = command;
            sceneRenderer.SubmitSkinnedForShadow({.mesh       = &mesh,
                                                  .unit       = LodUnit(transform.WorldMatrix, animComp),
                                                  .vaoId      = mesh.GetVaoId(level),
                                                  .indexCount = mesh.GetIndexCount(level),
                                                  .transform  = transform.WorldMatrix,
                                                  .bones      = &bones,
                                                  .hasBones   = hasBones,
                                                  .command    = command + std::min(level, levels - 1)});
        }
        // The first figure on a shared pose hands its bones over; the others on it reuse them.
        if (shared && pose != 0 && known == sharedPoses.end()) sharedPoses[shared] = {pose, rootPose};
    }
    }


    // Process batches
    {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::Batching", ProfilerColors::Emerald);
    uint32_t batchCount       = 0;
    uint32_t instancedObjects = 0;

    for (auto& [key, instances] : instanceBatches_) {
        if (instances.empty()) continue;

        batchCount++;

        // Use cached resources instead of linear search (O(1) lookup)
        auto resourceIt = batchResources_.find(key);
        if (resourceIt == batchResources_.end()) continue;
        
        const auto& resources = resourceIt->second;
        const auto& va = resources.va;
        const auto& material = resources.material;

        if (!material || !va) continue;

        // Always use instanced rendering - even for single instances
        // This ensures consistent shader path (instanced.frag) for all objects
        instancedObjects += static_cast<uint32_t>(instances.size());

        // Get or create InstancedMesh for this batch
        auto it = instancedMeshCache_.find(key);
        if (it == instancedMeshCache_.end()) {
            // Create new InstancedMesh with capacity for growth
            uint32_t maxInstances =
                std::max(static_cast<uint32_t>(instances.size() * 2), 1000u);
            auto instancedMesh = std::make_shared<InstancedMesh>(va, maxInstances);
            it                 = instancedMeshCache_.emplace(key, instancedMesh).first;
            SE_LOG_INFO("Created InstancedMesh for batch with capacity {}", maxInstances);
        }

        auto& instancedMesh = it->second;

        // Check if we need to resize
        if (instances.size() > instancedMesh->GetMaxInstances()) {
            uint32_t newMax = static_cast<uint32_t>(instances.size() * 2);
            instancedMesh   = std::make_shared<InstancedMesh>(va, newMax);
            it->second      = instancedMesh;
            SE_LOG_INFO("Resized InstancedMesh to capacity {}", newMax);
        }

        // Upload instance data and draw
        instancedMesh->SetInstances(instances);

        // Ensure we have the instanced material loaded
        EnsureInstancedMaterial();

        // Submit to SceneRenderer for instanced rendering (use instanced material for proper
        // shader)
        if (instancedMaterial_) {
            sceneRenderer.SubmitInstanced(instancedMesh, instancedMaterial_, key.castsShadows, key.receivesShadows, key.emission, 1.0f);
        }
    }

    lastBatchCount_       = batchCount;
    lastInstancedObjects_ = instancedObjects;

    // Log stats periodically
    static int frameCount = 0;
    if (frameCount < 10 || frameCount % 300 == 0) {
        SE_LOG_INFO("RenderSystem: {} batches, {} instanced objects, {} skipped", batchCount,
                    instancedObjects, skippedCount);
    }
    frameCount++;
    
    // Track instance counts for next frame's reserve() optimization
    for (const auto& [key, instances] : instanceBatches_) {
        lastFrameInstanceCounts_[key] = instances.size();
    }
    } // End Batching scope

    // Everything is submitted: the frame's shadow maps and depth now, then the characters in colour.
    sceneRenderer.RenderLightPasses();

    // Process entities with SkinnedModelComponent (animated models with bone data in vertices)
    {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::SkinnedRender", ProfilerColors::Alizarin);
    auto skinnedView = scene.GetAllEntitiesWith<TransformComponent, SkinnedModelComponent>();
    for (auto entity : skinnedView) {
        auto& transform = skinnedView.get<TransformComponent>(entity);
        auto& skinnedComp = skinnedView.get<SkinnedModelComponent>(entity);

        if (!skinnedComp.IsVisible || !skinnedComp.model) {
            skippedCount++;
            continue;
        }
        // Every mesh of it placed as cluster geometry: nothing to draw here (no bones to set).
        if (!skinnedComp.AsClusters.empty() && std::all_of(skinnedComp.AsClusters.begin(), skinnedComp.AsClusters.end(), [](uint8_t c) { return c != 0; })) continue;

        // Check for AnimatorComponent for bone matrices
        AnimatorComponent* animComp = nullptr;
        if (scene.GetRegistry().all_of<AnimatorComponent>(entity)) {
            animComp = &scene.GetRegistry().get<AnimatorComponent>(entity);
        }

        // Off the screen: only its levels are chosen (its shadow may be in view, at the same ones).
        if (!sceneRenderer.SkinnedInView(transform.WorldMatrix)) {
            const auto& meshes = skinnedComp.model->GetMeshes();
            if (skinnedComp.LodLevels.size() != meshes.size()) skinnedComp.LodLevels.assign(meshes.size(), -1);
            skinnedComp.LodFrom.assign(meshes.size(), -1), skinnedComp.LodShare.assign(meshes.size(), 0.0f);
            const float scale = LodUnit(transform.WorldMatrix, animComp);
            const float away  = std::max(glm::distance(lodEye, glm::vec3(transform.WorldMatrix[3]) + glm::vec3(0.0f, 1.0f, 0.0f)) - 1.0f, 0.05f);
            for (size_t m = 0; m < meshes.size(); ++m)
                skinnedComp.LodLevels[m] = AutoLod::Enabled() && meshes[m].LodCount() > 1
                                               ? MeshLod::Select(meshes[m].LodErrors(), away / scale, lodFov, lodHeight, AutoLod::Pixels(), skinnedComp.LodLevels[m])
                                               : 0;
            skippedCount++;
            continue;
        }

        // Get skinned shader
        EnsureSkinnedMaterial();
        if (!skinnedMaterial_) continue;

        auto shader = sceneRenderer.UnlitOr(skinnedMaterial_->GetShader());
        if (!shader) continue;

        shader->bind();

        // Set view/projection matrices (use SceneRenderer's jittered projection so skinned pixels
        // align with the G-buffer, screen-probe GI, short-range AO, and TAA)
        shader->setMat4("uView", camera.getViewMatrix());
        shader->setMat4("uProj", sceneRenderer.GetProjectionMatrix());

        // Set bone matrices
        bool hasBones = animComp && animComp->HasBones();
        shader->setInt("uHasBones", hasBones ? 1 : 0);
        
        if (hasBones) {
            const auto& boneMatrices = animComp->GetBoneMatrices();
            
            // Initialize cached uniform locations once
            InitBoneUniformLocations(shader.get());
            
            // Use cached locations for fast bone matrix setting
            for (size_t i = 0; i < boneMatrices.size() && i < MAX_BONES; ++i) {
                shader->setMat4ByLocation(boneUniformLocations_[i], boneMatrices[i]);
            }
        }

        // Set model matrix
        shader->setMat4("uModel", transform.WorldMatrix);

        // Set lighting uniforms
        auto light = sceneRenderer.GetDirectionalLight();
        shader->setVec3("uLightDirection", -light.Direction);
        shader->setVec3("uLightColor", light.Color);
        shader->setFloat("uLightIntensity", light.Active ? light.Intensity : 0.0f);
        sceneRenderer.BindLightingExtras(*shader);
        sceneRenderer.BindSunShadow(*shader);
        shader->setFloat("uAmbientStrength", 0.3f);
        shader->setFloat("uReceiveShadows", skinnedComp.ReceiveShadows ? 1.0f : 0.0f);
        shader->setFloat("uShadowsEnabled", sceneRenderer.IsShadowsEnabled() ? 1.0f : 0.0f);
        shader->setFloat("uAOStrength", sceneRenderer.GetAOStrength());
        shader->setFloat("uAORadius", sceneRenderer.GetAORadius());
        shader->setInt("uDebugMode", sceneRenderer.GetDebugMode());
        shader->setInt("uSSAOTexture", 13);
        if (const uint32_t ssao = sceneRenderer.GetSSAOTexture(); ssao != 0 && !sceneRenderer.IsShortRangeAOActive()) {
            glActiveTexture(GL_TEXTURE13);
            glBindTexture(GL_TEXTURE_2D, ssao);
            glActiveTexture(GL_TEXTURE0);
            shader->setInt("uHasSSAO", 1);
            shader->setVec2("uScreenSize", glm::vec2(sceneRenderer.GetScreenWidth(), sceneRenderer.GetScreenHeight()));
        } else {
            shader->setInt("uHasSSAO", 0);
        }
        
        // Bind shadow map texture (from previous frame for receive shadows)
        shader->setMat4("uLightSpaceMatrix", sceneRenderer.GetLightSpaceMatrix());
        shader->setInt("uShadowMap", 0);
        glActiveTexture(GL_TEXTURE0);
        uint32_t shadowTex = sceneRenderer.GetShadowDepthTexture();
        if (shadowTex != 0) {
            glBindTexture(GL_TEXTURE_2D, shadowTex);
        }
        
        // Set IBL uniforms (get from SceneRenderer's IBL data)
        const auto& iblData = sceneRenderer.GetEnvironmentLighting();
        shader->setVec3Array("uSH", iblData.SphericalHarmonics, 9);
        shader->setFloat("uIBLIntensity", iblData.Intensity);
        shader->setVec3("uSkyColor", iblData.SkyColor);
        shader->setVec3("uGroundColor", iblData.GroundColor);
        shader->setFloat("uExposure", sceneRenderer.GetExposure());

        // Set default texture uniforms
        shader->setInt("uHasAlbedo", 0);
        shader->setInt("uHasNormal", 0);
        shader->setInt("uNormalFormat", 0);
        shader->setInt("uHasSpecular", 0);
        shader->setInt("uHasAO", 0);
        shader->setInt("uHasMetallic", 0);
        shader->setInt("uHasRoughness", 0);
        shader->setInt("uHasEmissive", 0);
        shader->setInt("uHasMetallicRoughness", 0);
        shader->setVec4("uBaseColor", glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
        shader->setFloat("uMetallicFactor", 0.0f);
        shader->setFloat("uRoughnessFactor", 0.5f);
        shader->setFloat("uReflectance", 0.5f);
        shader->setFloat("uAOFactor", 1.0f);
        shader->setFloat("uNormalScale", 1.0f);
        shader->setFloat("uShininess", 32.0f);
        shader->setVec3("uSheenColor", glm::vec3(0.0f));
        shader->setFloat("uSheenRoughness", 0.0f);
        shader->setVec3("uSubsurfaceColor", glm::vec3(0.0f));
        shader->setFloat("uSubsurfacePower", 0.0f);
        shader->setFloat("uThickness", 0.0f);

        // Each mesh at the level its distance needs: the coarsest whose error is under a pixel from
        // here (the model's size is the transform's; its origin is at the feet, so the distance is
        // taken to a point a metre up, less a metre for its reach).
        const size_t meshCount = skinnedComp.model->GetMeshes().size();
        if (skinnedComp.LodLevels.size() != meshCount) skinnedComp.LodLevels.assign(meshCount, -1);
        if (skinnedComp.LodFrom.size() != meshCount) skinnedComp.LodFrom.assign(meshCount, -1), skinnedComp.LodShare.assign(meshCount, 0.0f);
        const float lodStep = AutoLod::HandOver() > 0.0f ? std::clamp(Time::DeltaTime(), 0.0f, 0.1f) / AutoLod::HandOver() : 2.0f;
        // SE_AUTO_LOD_SHOW_FADE=1: every mesh held half way between its two finest levels, to look at the hand-over.
        static const bool showFade = [] {
            const char* e = std::getenv("SE_AUTO_LOD_SHOW_FADE");
            return e && e[0] == '1';
        }();
        const float lodScale = LodUnit(transform.WorldMatrix, animComp);
        const float lodDist  = std::max(glm::distance(lodEye, glm::vec3(transform.WorldMatrix[3]) + glm::vec3(0.0f, 1.0f, 0.0f)) - 1.0f, 0.05f);
        size_t      lodMesh  = 0;

        // Draw all meshes
        for (const auto& mesh : skinnedComp.model->GetMeshes()) {
            int&   lodLevel = skinnedComp.LodLevels[lodMesh];
            int&   lodFrom  = skinnedComp.LodFrom[lodMesh];
            float& lodShare = skinnedComp.LodShare[lodMesh];
            ++lodMesh;
            if (lodMesh - 1 < skinnedComp.AsClusters.size() && skinnedComp.AsClusters[lodMesh - 1]) continue;  // (placed as cluster geometry)
            // A hand-over under way is finished before another is begun: the level waits.
            if (lodFrom < 0) {
                const int before = lodLevel;
                lodLevel         = AutoLod::Enabled() && mesh.LodCount() > 1
                                       ? MeshLod::Select(mesh.LodErrors(), lodDist / lodScale, lodFov, lodHeight, AutoLod::Pixels(), lodLevel)
                                       : 0;
                // (Its first frame has nothing to hand over from.)
                if (before >= 0 && before != lodLevel && lodStep < 1.0f) lodFrom = before, lodShare = 0.0f;
            }
            if (lodFrom >= 0) {
                lodShare += lodStep;
                if (lodShare >= 1.0f) lodFrom = -1, lodShare = 0.0f;
            }
            if (showFade && mesh.LodCount() > 1) lodLevel = 1, lodFrom = 0, lodShare = 0.5f;
            lodStats.SkinnedFull  += mesh.GetIndexCount() / 3;
            lodStats.SkinnedDrawn += mesh.GetIndexCount(lodLevel) / 3 + (lodFrom >= 0 ? mesh.GetIndexCount(lodFrom) / 3 : 0);
            if (lodLevel > 0) ++lodStats.Coarser;
            auto texMat = mesh.GetMaterial();
            
            // Use MaterialInstance if available (new unified system)
            auto matInstance = mesh.GetMaterialInstance();
            if (matInstance) {
                matInstance->Bind(shader.get());
            } else {
                // Fallback to legacy TextureMaterial binding
                int hasAlbedo = 0, hasNormal = 0, hasSpecular = 0, hasAO = 0;
                int hasRoughness = 0, hasMetallic = 0, hasEmissive = 0;
                
                if (texMat) {
                    if (texMat->HasAlbedo()) {
                        texMat->Albedo->Bind(1);
                        hasAlbedo = 1;
                    }
                    if (texMat->HasNormal()) {
                        texMat->Normal->Bind(2);
                        hasNormal = 1;
                    }
                    if (texMat->HasSpecular()) {
                        texMat->Specular->Bind(3);
                        hasSpecular = 1;
                    }
                    if (texMat->HasAO()) {
                        texMat->AO->Bind(4);
                        hasAO = 1;
                    }
                    if (texMat->HasRoughness()) {
                        texMat->Roughness->Bind(5);
                        hasRoughness = 1;
                    }
                    if (texMat->HasMetallic()) {
                        texMat->Metallic->Bind(6);
                        hasMetallic = 1;
                    }
                    if (texMat->HasEmissive()) {
                        texMat->Emissive->Bind(7);
                        hasEmissive = 1;
                    }
                    
                    shader->setVec4("uBaseColor", texMat->BaseColor);
                    shader->setFloat("uMetallicFactor", texMat->MetallicFactor);
                    shader->setFloat("uRoughnessFactor", texMat->RoughnessFactor);
                    shader->setVec3("uEmissiveColor", texMat->EmissiveColor * PreExposure());
                    // Cloth's soft glow at grazing angles, and light under the skin.
                    shader->setVec3("uSheenColor", texMat->SheenColor);
                    shader->setFloat("uSheenRoughness", texMat->SheenRoughness);
                    shader->setVec3("uSubsurfaceColor", texMat->SubsurfaceColor);
                    shader->setFloat("uSubsurfacePower", glm::dot(texMat->SubsurfaceColor, texMat->SubsurfaceColor) > 0.0f ? 6.0f : 0.0f);
                    shader->setFloat("uThickness", texMat->SubsurfaceThin);
                }
                
                // Set sampler uniform locations
                shader->setInt("uAlbedoMap", 1);
                shader->setInt("uNormalMap", 2);
                shader->setInt("uSpecularMap", 3);
                shader->setInt("uAOMap", 4);
                shader->setInt("uRoughnessMap", 5);
                shader->setInt("uMetallicMap", 6);
                shader->setInt("uEmissiveMap", 7);
                
                // Set texture presence flags
                shader->setInt("uHasAlbedo", hasAlbedo);
                shader->setInt("uHasNormal", hasNormal);
                shader->setInt("uNormalFormat", hasNormal ? texMat->NormalFormat : 0);
                shader->setInt("uHasSpecular", hasSpecular);
                shader->setInt("uHasAO", hasAO);
                shader->setInt("uHasRoughness", hasRoughness);
                shader->setInt("uHasMetallic", hasMetallic);
                shader->setInt("uHasEmissive", hasEmissive);
            }
            
            const int command = lodMesh - 1 < skinnedComp.Commands.size() ? skinnedComp.Commands[lodMesh - 1] : -1;
            auto      draw    = [&](int level) {
                level = level < 0 || level >= mesh.LodCount() ? 0 : level;
                sceneRenderer.DrawFigure(mesh.GetVaoId(level), mesh.GetIndexCount(level), command >= 0 ? command + level : -1);
            };
            if (lodFrom >= 0) {
                // Both levels, each over its own share of the pixels: the one coming in, then the one going.
                shader->setFloat("uLodFade", std::clamp(lodShare, 0.01f, 0.99f));
                draw(lodLevel);
                shader->setFloat("uLodFade", -std::clamp(lodShare, 0.01f, 0.99f));
                draw(lodFrom);
                shader->setFloat("uLodFade", 0.0f);
            } else {
                shader->setFloat("uLodFade", 0.0f);
                draw(lodLevel);
            }

        }
        
        // Debug log
        static int skinnedDebugCount = 0;
        if (skinnedDebugCount < 5 || skinnedDebugCount % 300 == 0) {
            glm::vec3 worldPos = glm::vec3(transform.WorldMatrix[3]);
            SE_LOG_INFO("RenderSystem: Drew SkinnedModel '{}' at ({:.2f},{:.2f},{:.2f}), {} meshes, hasBones={}",
                        skinnedComp.model->GetName(), worldPos.x, worldPos.y, worldPos.z,
                        skinnedComp.model->GetMeshCount(), hasBones);
        }
        skinnedDebugCount++;
    }
    } // End SkinnedModelComponent scope

    // SE_AUTO_LOD_LOG=1: what the levels of detail saved, once every two seconds or so.
    {
        static const bool log = [] {
            const char* e = std::getenv("SE_AUTO_LOD_LOG");
            return e && e[0] == '1';
        }();
        static uint32_t frame = 0;
        if (log && ++frame % 120 == 0) {
            std::printf("## autolod static %llu / %llu triangles, skinned %llu / %llu, %u submissions below their finest level\n",
                        static_cast<unsigned long long>(lodStats.Drawn), static_cast<unsigned long long>(lodStats.Full),
                        static_cast<unsigned long long>(lodStats.SkinnedDrawn), static_cast<unsigned long long>(lodStats.SkinnedFull), lodStats.Coarser);
            std::fflush(stdout);
        }
    }

    sceneRenderer.EndScene();
    sceneRenderer.FinishFrame();  // Execute post-processing after all rendering is complete
}

}  // namespace se
