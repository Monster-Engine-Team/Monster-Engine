// RenderSystem's characters: submitted with everything else for the shadow maps and the depth, or placed as cluster
// geometry; then, those that are not, drawn in colour once the frame's shadow maps are there.
#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

#include "engine/Camera.h"
#include "engine/Shader.h"
#include "engine/core/Time.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/RenderSystem.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/MaterialInstance.h"
#include "engine/renderer/PreExposure.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

AnimatorComponent* AnimatorOf(Scene& scene, entt::entity entity) { return scene.GetRegistry().try_get<AnimatorComponent>(entity); }

// How big one unit of a character's bind pose is in the world: the bones carry it from the units it
// was made in (often a centimetre) to the character's, and its levels of detail's errors are in those.
float LodUnit(const glm::mat4& world, const AnimatorComponent* animator) {
    glm::mat4 m = world;
    if (animator && animator->HasBones() && !animator->GetBoneMatrices().empty()) m = world * animator->GetBoneMatrices()[0];
    return std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])), 1e-6f});
}

// How far a character is, in its own units: its origin is at the feet, so to a point a metre up, less a metre for its reach.
float LodDistance(const glm::vec3& eye, const glm::mat4& world, const AnimatorComponent* animator) {
    return std::max(glm::distance(eye, glm::vec3(world[3]) + glm::vec3(0.0f, 1.0f, 0.0f)) - 1.0f, 0.05f) / LodUnit(world, animator);
}

// As cluster geometry the bind pose is in the source's own units and axes (a centimetre and z up, often) and the bones
// carry it into the character's. The copy is placed by its root bone's matrix (the bind pose to the pose, as near as the
// whole body goes) and the bones are handed over relative to it: the clusters' bounds and errors are then about where and
// how big the posed mesh is, which is what its levels are chosen and its copy culled by.
struct ClusterPose {
    const void*            shared = nullptr;  // a pose many are in (AnimatorComponent::sharedPose): handed over once
    bool                   known  = false;    // ... and was, by another figure
    uint32_t               pose   = 0;        // where the cluster renderer has the bones; 0: not handed over yet
    glm::mat4              world{1.0f};
    glm::vec4              sphere{0.0f};
    std::vector<glm::mat4> bones;             // relative to the root's, unless known
    glm::mat4              root{1.0f};
};
struct SharedPose {
    uint32_t  pose;
    glm::mat4 root;
};

glm::mat4 RootPose(const SkinnedModel& model, const std::vector<glm::mat4>& bones) {
    size_t root = 0;
    if (const auto& data = model.GetModelData()) {
        const auto found = std::find_if(data->Bones.begin(), data->Bones.end(), [](const auto& b) { return b.ParentIndex < 0; });
        if (found != data->Bones.end()) root = static_cast<size_t>(found - data->Bones.begin());
    }
    return root < bones.size() && std::abs(glm::determinant(glm::mat3(bones[root]))) > 1e-12f ? bones[root] : glm::mat4(1.0f);
}

void PoseForClusters(const SkinnedModel& model, const std::vector<glm::mat4>& bones, const glm::mat4& world, size_t mostBones,
                     const std::unordered_map<const void*, SharedPose>& sharedPoses, ClusterPose& out) {
    const auto had = out.shared ? sharedPoses.find(out.shared) : sharedPoses.end();
    out.known      = had != sharedPoses.end();
    if (out.known) {
        out.pose = had->second.pose, out.root = had->second.root;
    } else {
        out.pose = 0, out.root = RootPose(model, bones);
        const glm::mat4 toRoot = glm::inverse(out.root);
        out.bones.resize(std::min(bones.size(), mostBones));
        for (size_t b = 0; b < out.bones.size(); ++b) out.bones[b] = toRoot * bones[b];
    }
    out.world = world * out.root;
    // The copy's sphere: the bind pose's box, half as wide again (an arm raised or a step out).
    const BoundingBox& box = model.GetBoundingBox();
    const float        s   = std::max({glm::length(glm::vec3(out.world[0])), glm::length(glm::vec3(out.world[1])), glm::length(glm::vec3(out.world[2]))});
    out.sphere = glm::vec4(glm::vec3(out.world * glm::vec4(box.GetCenter(), 1.0f)), 0.75f * glm::length(box.Max - box.Min) * s);
}

struct MapSlot {
    const char* sampler;
    const char* has;
    std::shared_ptr<Texture> TextureMaterial::*map;
};
// (The first on unit 1: unit 0 is the shadow map's.)
constexpr MapSlot kMaps[] = {{"uAlbedoMap", "uHasAlbedo", &TextureMaterial::Albedo},          {"uNormalMap", "uHasNormal", &TextureMaterial::Normal},
                             {"uSpecularMap", "uHasSpecular", &TextureMaterial::Specular},    {"uAOMap", "uHasAO", &TextureMaterial::AO},
                             {"uRoughnessMap", "uHasRoughness", &TextureMaterial::Roughness}, {"uMetallicMap", "uHasMetallic", &TextureMaterial::Metallic},
                             {"uEmissiveMap", "uHasEmissive", &TextureMaterial::Emissive}};

// The look of a mesh that has no MaterialInstance.
void SetTextureLook(const Shader& shader, const TextureMaterial* look) {
    int unit = 1;
    for (const MapSlot& slot : kMaps) {
        const Texture* map = look ? (look->*slot.map).get() : nullptr;
        if (map) map->Bind(static_cast<uint32_t>(unit));
        shader.setInt(slot.sampler, unit++);
        shader.setInt(slot.has, map ? 1 : 0);
    }
    shader.setInt("uNormalFormat", look && look->HasNormal() ? look->NormalFormat : 0);
    if (!look) return;
    shader.setVec4("uBaseColor", look->BaseColor);
    shader.setFloat("uMetallicFactor", look->MetallicFactor);
    shader.setFloat("uRoughnessFactor", look->RoughnessFactor);
    shader.setVec3("uEmissiveColor", look->EmissiveColor * PreExposure());
    // Cloth's soft glow at grazing angles, and light under the skin.
    shader.setVec3("uSheenColor", look->SheenColor);
    shader.setFloat("uSheenRoughness", look->SheenRoughness);
    shader.setVec3("uSubsurfaceColor", look->SubsurfaceColor);
    shader.setFloat("uSubsurfacePower", glm::dot(look->SubsurfaceColor, look->SubsurfaceColor) > 0.0f ? 6.0f : 0.0f);
    shader.setFloat("uThickness", look->SubsurfaceThin);
}

// What a look leaves out, for the figure's first mesh: the one drawn before may have set it.
void ResetLook(const Shader& shader) {
    shader.setInt("uHasMetallicRoughness", 0);
    shader.setVec4("uBaseColor", glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
    shader.setFloat("uMetallicFactor", 0.0f);
    shader.setFloat("uRoughnessFactor", 0.5f);
    shader.setFloat("uReflectance", 0.5f);
    shader.setFloat("uAOFactor", 1.0f);
    shader.setFloat("uNormalScale", 1.0f);
    shader.setFloat("uShininess", 32.0f);
    shader.setVec3("uSheenColor", glm::vec3(0.0f));
    shader.setFloat("uSheenRoughness", 0.0f);
    shader.setVec3("uSubsurfaceColor", glm::vec3(0.0f));
    shader.setFloat("uSubsurfacePower", 0.0f);
    shader.setFloat("uThickness", 0.0f);
}

// What is the same for every character of a frame: the view, the sun, the sky, the shadow maps.
void SetFrame(const Shader& shader, const Camera& camera, const SceneRenderer& renderer) {
    shader.bind();
    shader.setMat4("uView", camera.getViewMatrix());
    shader.setMat4("uProj", renderer.GetProjectionMatrix());  // (jittered as the G-buffer's is)
    const auto& sun = renderer.GetDirectionalLight();
    shader.setVec3("uLightDirection", -sun.Direction);
    shader.setVec3("uLightColor", sun.Color);
    shader.setFloat("uLightIntensity", sun.Active ? sun.Intensity : 0.0f);
    renderer.BindLightingExtras(shader);
    renderer.BindSunShadow(shader);
    shader.setFloat("uAmbientStrength", 0.3f);
    shader.setFloat("uShadowsEnabled", renderer.IsShadowsEnabled() ? 1.0f : 0.0f);
    shader.setFloat("uAOStrength", renderer.GetAOStrength());
    shader.setFloat("uAORadius", renderer.GetAORadius());
    shader.setInt("uDebugMode", renderer.GetDebugMode());
    const uint32_t ssao = renderer.IsShortRangeAOActive() ? 0 : renderer.GetSSAOTexture();
    shader.setInt("uSSAOTexture", 13);
    shader.setInt("uHasSSAO", ssao != 0 ? 1 : 0);
    if (ssao != 0) {
        glActiveTexture(GL_TEXTURE13);
        glBindTexture(GL_TEXTURE_2D, ssao);
        shader.setVec2("uScreenSize", glm::vec2(renderer.GetScreenWidth(), renderer.GetScreenHeight()));
    }
    shader.setMat4("uLightSpaceMatrix", renderer.GetLightSpaceMatrix());
    shader.setInt("uShadowMap", 0);
    glActiveTexture(GL_TEXTURE0);
    if (const uint32_t map = renderer.GetShadowDepthTexture(); map != 0) glBindTexture(GL_TEXTURE_2D, map);
    const auto& sky = renderer.GetEnvironmentLighting();
    shader.setVec3Array("uSH", sky.SphericalHarmonics, 9);
    shader.setFloat("uIBLIntensity", sky.Intensity);
    shader.setVec3("uSkyColor", sky.SkyColor);
    shader.setVec3("uGroundColor", sky.GroundColor);
    shader.setFloat("uExposure", renderer.GetExposure());
}

// The coarsest level whose error is under a pixel from `distance`, in the mesh's own units.
int LevelFor(const SkinnedMesh& mesh, float distance, const LodView& view, int current) {
    return AutoLod::Enabled() && mesh.LodCount() > 1 ? MeshLod::Select(mesh.LodErrors(), distance, view.Fov, view.Height, AutoLod::Pixels(), current) : 0;
}

// This frame's level of mesh `m`, and how far it has taken over from the one before. `step`: a frame's share of a hand-over.
void StepLevel(SkinnedModelComponent& figure, size_t m, const SkinnedMesh& mesh, float distance, const LodView& view, float step) {
    int&   level = figure.LodLevels[m];
    int&   from  = figure.LodFrom[m];
    float& share = figure.LodShare[m];
    if (from < 0) {  // (one under way is finished before another is begun)
        const int before = level;
        level            = LevelFor(mesh, distance, view, level);
        if (before >= 0 && before != level && step < 1.0f) from = before, share = 0.0f;
    }
    if (from >= 0) {
        share += step;
        if (share >= 1.0f) from = -1, share = 0.0f;
    }
    // SE_AUTO_LOD_SHOW_FADE=1: every mesh held half way between its two finest levels, to look at the hand-over.
    static const bool showFade = [] {
        const char* e = std::getenv("SE_AUTO_LOD_SHOW_FADE");
        return e && e[0] == '1';
    }();
    if (showFade && mesh.LodCount() > 1) level = 1, from = 0, share = 0.5f;
    AutoLodStats& stats = AutoLod::Stats();
    stats.SkinnedFull  += mesh.GetIndexCount() / 3;
    stats.SkinnedDrawn += mesh.GetIndexCount(level) / 3 + (from >= 0 ? mesh.GetIndexCount(from) / 3 : 0);
    if (level > 0) ++stats.Coarser;
}

void DrawLevels(const Shader& shader, SceneRenderer& renderer, const SkinnedModelComponent& figure, size_t m, const SkinnedMesh& mesh) {
    const auto draw = [&](int level, float fade) {
        level             = level < 0 || level >= mesh.LodCount() ? 0 : level;
        const int command = figure.Commands[m];
        shader.setFloat("uLodFade", fade);
        renderer.DrawFigure(mesh.GetVaoId(level), mesh.GetIndexCount(level), command >= 0 ? command + level : -1);
    };
    if (figure.LodFrom[m] < 0) return draw(figure.LodLevels[m], 0.0f);
    // Both levels, each over its own share of the pixels: the one coming in, then the one going.
    const float share = std::clamp(figure.LodShare[m], 0.01f, 0.99f);
    draw(figure.LodLevels[m], share);
    draw(figure.LodFrom[m], -share);
}

// The lists a figure keeps of its meshes, as long as its model has them.
void FitMeshes(SkinnedModelComponent& figure) {
    const size_t count = figure.model->GetMeshes().size();
    figure.AsClusters.assign(count, 0), figure.Commands.assign(count, -1);
    if (figure.LodLevels.size() != count) figure.LodLevels.assign(count, -1);
    if (figure.LodFrom.size() != count) figure.LodFrom.assign(count, -1), figure.LodShare.assign(count, 0.0f);
}

const std::vector<glm::mat4>& BonesOf(const AnimatorComponent* animator) {
    static const std::vector<glm::mat4> none;
    return animator && animator->HasBones() ? animator->GetBoneMatrices() : none;
}

}  // namespace

void RenderSystem::SetBones(const Shader& shader, const std::vector<glm::mat4>& bones) {
    shader.setInt("uHasBones", bones.empty() ? 0 : 1);
    if (!bones.empty()) shader.setMat4Array("uBoneMatrices", bones.data(), static_cast<int>(std::min(bones.size(), kMostBones)));
}

// A mesh for the shadow maps and the depth, at the level its colour was last drawn at. Returns its first draw (AddFigure).
int RenderSystem::SubmitCaster(SceneRenderer& renderer, const SkinnedMesh& mesh, int level, const glm::mat4& world, const AnimatorComponent* animator) {
    uint32_t  counts[16];
    const int levels = std::clamp(mesh.LodCount(), 1, 16);
    for (int i = 0; i < levels; ++i) counts[i] = mesh.GetIndexCount(i);
    const int command = renderer.AddFigure(world, counts, levels);
    renderer.SubmitSkinnedForShadow({.mesh       = &mesh,
                                     .unit       = LodUnit(world, animator),
                                     .vaoId      = mesh.GetVaoId(level),
                                     .indexCount = mesh.GetIndexCount(level),
                                     .transform  = world,
                                     .bones      = &BonesOf(animator),
                                     .hasBones   = animator && animator->HasBones(),
                                     .command    = command + std::min(level, levels - 1)});
    return command;
}

// A mesh made cluster geometry (AutoClusters::SkinnedEnabled) is placed, posed by its bones, and drawn in every pass with
// the rest of the cluster geometry (model.vert). The others are casters here, and drawn in colour by DrawSkinned.
void RenderSystem::SubmitSkinned(Scene& scene, SceneRenderer& renderer) {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::SkinnedCasters", ProfilerColors::Alizarin);
    const bool clusters = AutoClusters::SkinnedEnabled();
    if (clusters) EnsureModelMaterial();
    static std::unordered_map<const void*, SharedPose> sharedPoses;
    static ClusterPose                                 pose;
    sharedPoses.clear();
    auto figures = scene.GetAllEntitiesWith<TransformComponent, SkinnedModelComponent>();
    for (auto entity : figures) {
        const glm::mat4& world  = figures.get<TransformComponent>(entity).WorldMatrix;
        auto&            figure = figures.get<SkinnedModelComponent>(entity);
        if (!figure.model) continue;
        FitMeshes(figure);
        const AnimatorComponent* animator = AnimatorOf(scene, entity);
        const float              unit     = LodUnit(world, animator);
        for (const SkinnedMesh& mesh : figure.model->GetMeshes()) renderer.Wants().AskFigure(mesh.GetMaterial().get(), mesh.UvPerUnit() / unit, glm::vec3(world[3]));
        if (!figure.IsVisible || (!figure.CastShadows && !clusters)) continue;
        const bool               place    = clusters && animator && animator->HasBones();
        if (place) {
            pose.shared = animator->sharedPose.get();
            PoseForClusters(*figure.model, BonesOf(animator), world, kMostBones, sharedPoses, pose);
        }
        const auto& meshes = figure.model->GetMeshes();
        for (size_t m = 0; m < meshes.size(); ++m) {
            const SkinnedMesh& mesh = meshes[m];
            if (place && mesh.ClusterSource()) {
                const ClusterRenderer::Look look{modelMaterial_, mesh.GetMaterial(), glm::vec3(0.0f), 0.0f, figure.ReceiveShadows};
                figure.AsClusters[m] = renderer.AutoClustering().PlaceSkinned(renderer.Clusters(), mesh.ClusterSource(), look, pose.world, pose.bones.data(),
                                                                              pose.bones.size(), pose.pose, pose.sphere, figure.CastShadows);
            }
            if (!figure.AsClusters[m] && figure.CastShadows)
                figure.Commands[m] = SubmitCaster(renderer, mesh, std::max(figure.LodLevels[m], 0), world, animator);
        }
        if (place && pose.shared && !pose.known && pose.pose != 0) sharedPoses[pose.shared] = {pose.pose, pose.root};
    }
}

void RenderSystem::DrawSkinned(Scene& scene, const Camera& camera, SceneRenderer& renderer, const LodView& view) {
    SE_PROFILE_SCOPE_COLOR("RenderSystem::SkinnedRender", ProfilerColors::Alizarin);
    const float             step = AutoLod::HandOver() > 0.0f ? std::clamp(Time::DeltaTime(), 0.0f, 0.1f) / AutoLod::HandOver() : 2.0f;
    std::shared_ptr<Shader> shader;  // (made, and given what the frame has in common, by the first one in view)
    auto figures = scene.GetAllEntitiesWith<TransformComponent, SkinnedModelComponent>();
    for (auto entity : figures) {
        const glm::mat4& world  = figures.get<TransformComponent>(entity).WorldMatrix;
        auto&            figure = figures.get<SkinnedModelComponent>(entity);
        if (!figure.IsVisible || !figure.model) continue;
        if (!figure.AsClusters.empty() && std::ranges::all_of(figure.AsClusters, [](uint8_t c) { return c != 0; })) continue;
        const AnimatorComponent* animator = AnimatorOf(scene, entity);
        const auto&              meshes   = figure.model->GetMeshes();
        const float              distance = LodDistance(view.Eye, world, animator);
        if (!renderer.SkinnedInView(world)) {  // (its shadow may be in view, at the same levels)
            for (size_t m = 0; m < meshes.size(); ++m) figure.LodLevels[m] = LevelFor(meshes[m], distance, view, figure.LodLevels[m]), figure.LodFrom[m] = -1, figure.LodShare[m] = 0.0f;
            continue;
        }
        if (!shader) {
            EnsureSkinnedMaterial();
            shader = skinnedMaterial_ ? renderer.UnlitOr(skinnedMaterial_->GetShader()) : nullptr;
            if (!shader) return;
            SetFrame(*shader, camera, renderer);
        }
        SetBones(*shader, BonesOf(animator));
        shader->setMat4("uModel", world);
        shader->setFloat("uReceiveShadows", figure.ReceiveShadows ? 1.0f : 0.0f);
        ResetLook(*shader);
        for (size_t m = 0; m < meshes.size(); ++m) {
            if (figure.AsClusters[m]) continue;
            StepLevel(figure, m, meshes[m], distance, view, step);
            if (const auto* instance = meshes[m].GetMaterialInstance()) instance->Bind(shader.get());
            else SetTextureLook(*shader, meshes[m].GetMaterial().get());
            DrawLevels(*shader, renderer, figure, m, meshes[m]);
        }
    }
}

}  // namespace se
