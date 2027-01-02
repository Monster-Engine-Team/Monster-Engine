#include "engine/ecs/RenderSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <utility>

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/core/Parallel.h"
#include "engine/core/Project.h"
#include "engine/core/ServiceLocator.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/FoliageComponent.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkySystem.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/MaterialInstance.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/Model.h"

namespace se {

bool                      RenderSystem::initialized_          = false;
bool                      RenderSystem::sunFromScene_         = false;
uint32_t                  RenderSystem::lastBatchCount_       = 0;
uint32_t                  RenderSystem::lastInstancedObjects_ = 0;
uint32_t                  RenderSystem::skipped_              = 0;
std::shared_ptr<Material> RenderSystem::instancedMaterial_;
std::shared_ptr<Material> RenderSystem::modelMaterial_;
std::shared_ptr<Material> RenderSystem::skinnedMaterial_;
std::unordered_map<InstanceBatchKey, RenderSystem::Batch, InstanceBatchKeyHash> RenderSystem::batches_;
std::unordered_map<uint32_t, std::shared_ptr<TextureMaterial>>                  RenderSystem::debugLooks_;
StillModels RenderSystem::still_;
FarPlants   RenderSystem::far_;

size_t InstanceBatchKeyHash::operator()(const InstanceBatchKey& key) const {
    size_t hash = std::hash<const void*>()(key.va) ^ (std::hash<const void*>()(key.mat) << 1) ^ (size_t(key.castsShadows) << 2) ^ (size_t(key.receivesShadows) << 3);
    for (int i = 0; i < 3; ++i) hash = hash * 31 + std::hash<float>()(key.emission[i]);
    return hash;
}

namespace {

// A material of assets/shaders/core/<file>.vert and .frag; none where they are not there.
std::shared_ptr<Material> CoreMaterial(const char* shaderName, const std::string& file) {
    const std::filesystem::path vert = ResolveAsset("assets/shaders/core/" + file + ".vert"), frag = ResolveAsset("assets/shaders/core/" + file + ".frag");
    if (!std::filesystem::exists(vert) || !std::filesystem::exists(frag)) {
        SE_LOG_ERROR("Shaders not found: {}", vert.string());
        return nullptr;
    }
    const auto shader   = MaterialManager::GetShader(shaderName, vert, frag);
    auto       material = shader ? MaterialManager::CreateMaterial(shader) : nullptr;
    if (!material) SE_LOG_ERROR("No material could be made of {}", vert.string());
    return material;
}

LodView ViewOf(const Camera& camera, const glm::mat4& projection) {
    GLint viewport[4] = {0, 0, 1920, 1080};
    glGetIntegerv(GL_VIEWPORT, viewport);
    return {.Eye    = glm::vec3(glm::inverse(camera.getViewMatrix())[3]),
            .Fov    = 2.0f * std::atan(1.0f / std::max(std::abs(projection[1][1]), 1e-4f)),
            .Height = static_cast<float>(std::max(viewport[3], 240))};
}

// The mesh as it is drawn this frame: itself, or a coarser level of it.
const std::shared_ptr<VertexArray>& LevelOf(MeshRenderComponent& mesh, const glm::mat4& world, const LodView& view) {
    const std::shared_ptr<VertexArray>& whole = mesh.vertex_array;
    // (Made cluster geometry, or still to be: the whole mesh, its detail chosen cluster by cluster.)
    if (whole->Lods().empty() || AutoClusters::Wanted(*whole)) return whole;
    float       scale    = 1.0f;
    const float distance = AutoLod::Distance(*whole, world, view.Eye, &scale);
    const auto& drawn    = AutoLod::Pick(whole, distance, scale, view.Fov, view.Height, &mesh.LodLevel);
    AutoLodStats& stats  = AutoLod::Stats();
    if (whole->GetIndexBuffer() && drawn->GetIndexBuffer()) {
        stats.Full  += whole->GetIndexBuffer()->GetCount() / 3;
        stats.Drawn += drawn->GetIndexBuffer()->GetCount() / 3;
    }
    if (drawn != whole) ++stats.Coarser;
    return drawn;
}

// SE_AUTO_LOD_LOG=1: what the levels of detail saved, once every two seconds or so.
void LogLevels() {
    static const bool log = [] {
        const char* e = std::getenv("SE_AUTO_LOD_LOG");
        return e && e[0] == '1';
    }();
    static uint32_t frame = 0;
    if (!log || ++frame % 120 != 0) return;
    const AutoLodStats& s = AutoLod::Stats();
    std::printf("## autolod static %llu / %llu triangles, skinned %llu / %llu, %u submissions below their finest level\n", static_cast<unsigned long long>(s.Drawn),
                static_cast<unsigned long long>(s.Full), static_cast<unsigned long long>(s.SkinnedDrawn), static_cast<unsigned long long>(s.SkinnedFull), s.Coarser);
    std::fflush(stdout);
}

}  // namespace

void RenderSystem::EnsureInstancedMaterial() {
    if (instancedMaterial_) return;
    instancedMaterial_ = CoreMaterial("InstancedShader", "instanced");
    if (instancedMaterial_) instancedMaterial_->SetFloat("uSpecularStrength", 0.5f);
}

void RenderSystem::EnsureModelMaterial() {
    if (!modelMaterial_) modelMaterial_ = CoreMaterial("ModelShader", "model");
}

void RenderSystem::EnsureSkinnedMaterial() {
    if (!skinnedMaterial_) skinnedMaterial_ = CoreMaterial("SkinnedModelShader", "skinned_model");
}

void RenderSystem::Init() {
    if (initialized_) SE_LOG_WARN("RenderSystem already initialized");
    initialized_ = true;
}

void RenderSystem::Shutdown() {
    if (!initialized_) return;
    SkySystem::Shutdown();
    batches_.clear();
    debugLooks_.clear();
    far_.Clear();
    instancedMaterial_.reset();
    modelMaterial_.reset();
    skinnedMaterial_.reset();
    initialized_ = false;
}

void RenderSystem::Render(Scene& scene, const Camera& camera, float aspectRatio) {
    if (!initialized_) {
        SE_LOG_ERROR("RenderSystem not initialized!");
        return;
    }
    if (!ServiceLocator::Get().HasSceneRenderer()) {
        SE_LOG_ERROR("SceneRenderer not available in ServiceLocator!");
        return;
    }
    SceneRenderer& renderer = ServiceLocator::Get().GetSceneRenderer();
    SetSun(scene, renderer);
    SkySystem::Apply(scene, renderer);

    renderer.BeginFrame();
    const glm::mat4 projection = camera.getProjectionMatrix(aspectRatio);
    renderer.BeginScene(camera, projection);
    const LodView view = ViewOf(camera, projection);
    AutoLod::Stats()   = AutoLodStats{};
    skipped_           = 0;
    SubmitMeshes(scene, renderer, view);
    SubmitModels(scene, renderer, view);
    FoliageComponent::Submit(scene, renderer, modelMaterial_);
    SubmitSkinned(scene, renderer);
    SubmitBatches(renderer);

    renderer.RenderLightPasses();
    DrawSkinned(scene, camera, renderer, view);
    LogLevels();
    renderer.EndScene();
    renderer.FinishFrame();
}

// The first enabled directional light of the scene.
void RenderSystem::SetSun(Scene& scene, SceneRenderer& renderer) {
    bool lit    = false;
    auto lights = scene.GetAllEntitiesWith<TransformComponent, DirectionalLightComponent>();
    for (auto entity : lights) {
        const auto& transform = lights.get<TransformComponent>(entity);
        const auto& light     = lights.get<DirectionalLightComponent>(entity);
        if (!light.Enabled) continue;
        glm::vec3 direction = -transform.GetForward();
        if (glm::length(direction) <= 0.0f) direction = glm::vec3(0.0f, -1.0f, 0.0f);
        SceneRenderer::DirectionalLightData sun;
        sun.Direction   = glm::normalize(direction);
        sun.Position    = transform.Position;
        sun.Color       = light.Color;
        sun.Intensity   = glm::max(light.Intensity, 0.0f);
        sun.CastShadows = light.CastShadows;
        sun.Active      = true;
        renderer.SetDirectionalLight(sun);
        lit = true;
        break;
    }
    // The sun of the scene drawn before does not stay; one that code gave the renderer does.
    if (sunFromScene_ && !lit) renderer.ClearDirectionalLight();
    sunFromScene_ = lit;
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

void RenderSystem::SubmitMeshes(Scene& scene, SceneRenderer& renderer, const LodView& view) {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::MeshRender", ProfilerColors::Turquoise);
    EnsureModelMaterial();
    const bool       modelShaderAsked = renderer.DebugAsksModelShader();
    InstanceBatchKey lastKey;  // (meshes made together often share a batch: found once for a run of them)
    Batch*           last   = nullptr;
    auto             meshes = scene.GetAllEntitiesWith<TransformComponent, MeshRenderComponent>();
    for (auto entity : meshes) {
        auto& mesh = meshes.get<MeshRenderComponent>(entity);
        if (!mesh.IsVisible || !mesh.vertex_array || !mesh.material) {
            ++skipped_;
            continue;
        }
        const glm::mat4& world = meshes.get<TransformComponent>(entity).WorldMatrix;
        if (mesh.customTextureMaterial && mesh.customTextureMaterial->HasAnyTexture()) {
            if (modelMaterial_)
                renderer.Submit(LevelOf(mesh, world, view), modelMaterial_, world, mesh.CastShadows, mesh.ReceiveShadows, 1.0f, mesh.customTextureMaterial, mesh.EmissiveColor,
                                mesh.EmissiveFactor);
            continue;
        }
        if (modelShaderAsked) {
            SubmitForDebug(renderer, mesh, world);
            continue;
        }
        const auto&            drawn = LevelOf(mesh, world, view);
        const InstanceBatchKey key{drawn.get(), mesh.material.get(), mesh.CastShadows, mesh.ReceiveShadows, mesh.EmissiveColor * mesh.EmissiveFactor};
        if (!last || !(key == lastKey)) {
            last    = &batches_[key];
            lastKey = key;
            if (!last->va) last->va = drawn, last->material = mesh.material;
        }
        last->copies.push_back({world, mesh.Color});
    }
}

// What a part of a model leaves in its shader: its instance's values, or its maps and colour.
void RenderSystem::SetSubmeshLook(Shader& shader, const SubMesh& submesh) {
    shader.bind();
    if (const auto instance = submesh.GetMaterialInstance()) return instance->Bind(&shader);
    const auto look = submesh.GetTextureMaterial();
    const std::pair<const char*, bool> has[] = {{"uHasAlbedo", look && look->HasAlbedo()}, {"uHasNormal", look && look->HasNormal()}, {"uHasSpecular", look && look->HasSpecular()}, {"uHasAO", look && look->HasAO()}};
    if (has[0].second) look->Albedo->Bind(1);
    if (has[1].second) look->Normal->Bind(2);
    if (has[2].second) look->Specular->Bind(3);
    if (has[3].second) look->AO->Bind(4);
    shader.setInt("uAlbedoMap", 1), shader.setInt("uNormalMap", 2), shader.setInt("uSpecularMap", 3), shader.setInt("uAOMap", 4);
    for (const auto& [name, on] : has) shader.setInt(name, on ? 1 : 0);
    shader.setInt("uNormalFormat", 0);
    shader.setVec4("uBaseColor", look ? look->BaseColor : glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
    shader.setFloat("uShininess", look ? look->Shininess : 32.0f);
}

void RenderSystem::SubmitModel(SceneRenderer& renderer, const StillModels::Seen& seen, const AnimatorComponent* animator, StillModels::LastLooks& lastLook) {
    const auto left = [&](const Shader* shader) { return std::ranges::find_if(lastLook, [&](const auto& l) { return l.first.get() == shader; }); };
    if (seen.posed) EnsureSkinnedMaterial();
    else EnsureModelMaterial();
    for (const auto& submesh : seen.model->GetSubMeshes()) {
        const auto va = submesh.GetVertexArray();
        if (!va) continue;
        auto material = seen.posed ? skinnedMaterial_ : submesh.GetMaterial();
        if (!material && !seen.posed) material = modelMaterial_;
        if (!material) continue;
        const auto shader = renderer.UnlitOr(material->GetShader());
        if (shader && seen.posed) {
            if (const auto l = left(shader.get()); l != lastLook.end()) SetSubmeshLook(*shader, *l->second), lastLook.erase(l);
            shader->bind();
            SetBones(*shader, animator->GetBoneMatrices());
            SetSubmeshLook(*shader, submesh);
        } else if (shader && submesh.GetMaterialInstance()) {
            if (const auto l = left(shader.get()); l != lastLook.end()) l->second = &submesh;
            else lastLook.emplace_back(shader, &submesh);
        }
        renderer.Submit(va, material, seen.world, seen.casts, seen.receives, 1.0f, submesh.GetTextureMaterial());
    }
}

void RenderSystem::SubmitModels(Scene& scene, SceneRenderer& renderer, const LodView& view) {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::ModelRender", ProfilerColors::SunFlower);
    // A submission carries its look, and its draw sets it. What an instance leaves in the shader is the last one's
    // alone: set once, not for every part of every copy.
    StillModels::LastLooks lastLook;
    auto&                  registry = scene.GetRegistry();
    const auto&            models   = registry.storage<ModelComponent>();
    const size_t           all      = models.size();
    still_.Begin(all);
    std::ignore = registry.storage<TransformComponent>(), std::ignore = registry.storage<AnimatorComponent>();  // (there before other threads ask)
    constexpr size_t kBlock = StillModels::kBlock, kBlocksARun = 32;
    const size_t     blocks = (all + kBlock - 1) / kBlock;
    far_.Begin(renderer, view, blocks);
    skipped_ += SumRuns<uint32_t>(blocks, kBlocksARun, [&](size_t from, size_t to) {
        std::array<StillModels::Seen, kBlock> seen;
        uint32_t                              skipped = 0;
        for (size_t b = from; b < to; ++b) {
            seen.fill({});
            for (size_t i = 0; i < std::min(kBlock, all - b * kBlock); ++i) {
                const entt::entity entity = models.data()[b * kBlock + i];
                const auto*        at     = std::as_const(registry).try_get<TransformComponent>(entity);
                const auto&        model  = models.get(entity);
                if (!at || !model.IsVisible || !model.model) {
                    ++skipped;
                    continue;
                }
                if (far_.Stand(b, model.model.get(), at->WorldMatrix)) continue;
                const auto* animator = std::as_const(registry).try_get<AnimatorComponent>(entity);
                seen[i]              = {model.model.get(), at->WorldMatrix, model.CastShadows, model.ReceiveShadows, animator && animator->HasBones()};
            }
            still_.Look(b, seen);
        }
        return skipped;
    });
    // Blocks by place in the storage: what is added comes last, and changes only the last.
    std::vector<std::shared_ptr<Model>> owners;
    // (Those placed again first: a renderer keeps what the frame before began with, PlacedFront.h.)
    std::vector<size_t> anew;
    for (size_t b = blocks; b-- > 0;)
        if (!still_.Place(b, renderer, lastLook)) anew.push_back(b);
    for (const size_t b : anew) {
        still_.BeginSubmit(b, renderer);
        owners.clear();
        const auto& seen = still_.Models(b);
        for (size_t i = kBlock; i-- > 0;) {
            if (!seen[i].model) continue;
            const entt::entity entity = models.data()[b * kBlock + i];
            owners.push_back(models.get(entity).model);
            SubmitModel(renderer, seen[i], registry.try_get<AnimatorComponent>(entity), lastLook);
        }
        still_.EndSubmit(b, renderer, owners, lastLook);
    }
    renderer.FinishStill();
    EnsureModelMaterial();
    far_.Submit(renderer, modelMaterial_);
    for (const auto& [shader, submesh] : lastLook) {
        shader->bind();
        shader->setInt("uHasBones", 0);
        SetSubmeshLook(*shader, *submesh);
    }
}

void RenderSystem::SubmitBatches(SceneRenderer& renderer) {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::Batching", ProfilerColors::Emerald);
    EnsureInstancedMaterial();
    lastBatchCount_ = lastInstancedObjects_ = 0;
    for (auto it = batches_.begin(); it != batches_.end();) {
        const InstanceBatchKey& key   = it->first;
        Batch&                  batch = it->second;
        if (batch.copies.empty()) {
            // (An emission that changes leaves a batch behind for each value it had: those go at once.)
            const uint32_t kept = key.emission == glm::vec3(0.0f) ? kBatchKept : 0;
            it                  = ++batch.idle > kept ? batches_.erase(it) : std::next(it);
            continue;
        }
        const auto count = static_cast<uint32_t>(batch.copies.size());
        batch.idle       = 0;
        ++lastBatchCount_, lastInstancedObjects_ += count;
        if (!batch.mesh || count > batch.mesh->GetMaxInstances()) batch.mesh = std::make_shared<InstancedMesh>(batch.va, std::max(count * 2, kLeastCopies));
        batch.mesh->SetInstances(batch.copies);
        batch.copies.clear();
        if (instancedMaterial_) renderer.SubmitInstanced(batch.mesh, instancedMaterial_, key.castsShadows, key.receivesShadows, key.emission, 1.0f);
        ++it;
    }
    static int frame = 0;
    if (frame++ % 300 == 0) SE_LOG_INFO("RenderSystem: {} batches, {} instanced objects, {} skipped", lastBatchCount_, lastInstancedObjects_, skipped_);
}

}  // namespace se
