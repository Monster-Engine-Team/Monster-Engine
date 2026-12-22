// The engine's own components, by name (ComponentRegistry.h).
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/BoneAttachmentComponent.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/gameplay/Character.h"
#include "engine/gameplay/PlayerController.h"
#include "engine/navigation/NavigationObstacleComponent.h"
#include "engine/navigation/PathfindingAgentComponent.h"
#include "engine/physics/Collider.h"
#include "engine/physics/RigidbodyComponent.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/MeshManager.h"
#include "engine/resources/ModelManager.h"
#include "engine/resources/TextureMaterialLoader.h"

namespace se {
namespace {

constexpr const char* kModels = ".fbx .gltf .glb .obj";

void LoadMesh(Entity, MeshRenderComponent& mesh) {
    if (mesh.Mesh.empty()) return;  // (made in code)
    mesh.vertex_array = MeshManager::GetPrimitive(mesh.Mesh);
    if (!mesh.material) mesh.material = MaterialManager::GetDefaultMaterial();
    mesh.customTextureMaterial = LoadTextureMaterial(mesh.MaterialFile);
    mesh.UseCustomPBR          = mesh.customTextureMaterial != nullptr;
}

void StartClip(Entity entity, AnimatorComponent& anim) {
    if (anim.ClipFile.empty() || !entity.HasComponent<SkinnedModelComponent>()) return;
    const auto data = entity.GetComponent<SkinnedModelComponent>().GetModelData();
    if (!data) return;
    const bool loop = anim.loop;
    anim.Init(data);
    anim.PlayClip(anim.ClipFile, loop);
    anim.playing = anim.autoPlay && anim.currentClip;
}

template <typename T>
ComponentBuilder<T> Collider(ComponentRegistry& r, const char* name) {
    return r.Register<T>(name).Category("Physics");
}

template <typename T>
void ColliderRest(ComponentBuilder<T> collider) {
    collider.Field("offset", &T::Offset)
        .Field("trigger", &T::IsTrigger)
        .Field("group", &T::CollisionGroup)
        .Field("mask", &T::CollisionMask);
}

}  // namespace

void RegisterEngineComponents(ComponentRegistry& r) {
    r.Register<TransformComponent>("Transform")
        .Category("Basics")
        .Required()
        .Field("position", &TransformComponent::Position)
        .Field("rotation", &TransformComponent::Rotation).Step(0.5f)
        .Field("scale", &TransformComponent::Scale).Step(0.01f)
        .OnChanged([](Entity, TransformComponent& t) { t.MarkDirty(); });

    r.Register<MeshRenderComponent>("MeshRenderer")
        .Category("Rendering")
        .Field("mesh", &MeshRenderComponent::Mesh).Options({"Cube", "Sphere", "Capsule", "Cylinder", "Plane"})
        .Field("material", &MeshRenderComponent::MaterialFile).File(".mstmat")
        .Field("color", &MeshRenderComponent::Color).Color()
        .Field("emissiveColor", &MeshRenderComponent::EmissiveColor).Color()
        .Field("emission", &MeshRenderComponent::EmissiveFactor).Range(0, 100)
        .Field("visible", &MeshRenderComponent::IsVisible)
        .Field("castShadows", &MeshRenderComponent::CastShadows)
        .Field("receiveShadows", &MeshRenderComponent::ReceiveShadows)
        .OnChanged(LoadMesh);

    r.Register<ModelComponent>("Model")
        .Category("Rendering")
        .Field("file", &ModelComponent::File).File(kModels)
        .Field("visible", &ModelComponent::IsVisible)
        .Field("castShadows", &ModelComponent::CastShadows)
        .Field("receiveShadows", &ModelComponent::ReceiveShadows)
        .OnChanged([](Entity, ModelComponent& m) {
            m.model = m.File.empty() ? nullptr : ModelManager::Load(m.File);
        });

    r.Register<SkinnedModelComponent>("SkinnedModel")
        .Category("Rendering")
        .Field("file", &SkinnedModelComponent::File).File(kModels)
        .Field("visible", &SkinnedModelComponent::IsVisible)
        .Field("castShadows", &SkinnedModelComponent::CastShadows)
        .Field("receiveShadows", &SkinnedModelComponent::ReceiveShadows)
        .OnChanged([](Entity e, SkinnedModelComponent& m) {
            const auto before = m.model;
            if (m.File.empty()) {
                m.model = nullptr;
            } else {
                m.LoadModel(m.File);
            }
            if (m.model != before && e.HasComponent<AnimatorComponent>())
                StartClip(e, e.GetComponent<AnimatorComponent>());
        });

    r.Register<AnimatorComponent>("Animator")
        .Category("Rendering")
        .Field("clip", &AnimatorComponent::ClipFile).File(".fbx .gltf .glb")
        .Field("autoPlay", &AnimatorComponent::autoPlay)
        .Field("speed", &AnimatorComponent::speed).Range(0, 10).Step(0.01f)
        .Field("loop", &AnimatorComponent::loop)
        .OnChanged(StartClip);

    r.Register<DirectionalLightComponent>("DirectionalLight")
        .Category("Rendering")
        .Field("color", &DirectionalLightComponent::Color).Color()
        .Field("intensity", &DirectionalLightComponent::Intensity).Range(0, 100).Step(0.05f)
        .Field("enabled", &DirectionalLightComponent::Enabled)
        .Field("castShadows", &DirectionalLightComponent::CastShadows);

    r.Register<SkyComponent>("Sky")
        .Category("Rendering")
        .Field("enabled", &SkyComponent::Enabled)
        .Field("haze", &SkyComponent::Haze).Range(0, 1).Step(0.005f)
        .Field("ground", &SkyComponent::Ground).Color();

    r.Register<CameraComponent>("Camera")
        .Category("Rendering")
        .Field("fieldOfView", &CameraComponent::FieldOfView).Range(1, 90).Step(0.25f)
        .Field("near", &CameraComponent::Near).Range(0.01, 10).Step(0.01f)
        .Field("far", &CameraComponent::Far).Range(1, 100000).Step(1.0f)
        .Field("active", &CameraComponent::Active);

    ColliderRest(Collider<BoxCollider>(r, "BoxCollider").Field("size", &BoxCollider::Size).Step(0.01f));
    ColliderRest(Collider<SphereCollider>(r, "SphereCollider").Field("radius", &SphereCollider::Radius).Range(0.001, 1000).Step(0.01f));
    ColliderRest(Collider<CapsuleCollider>(r, "CapsuleCollider")
                     .Field("radius", &CapsuleCollider::Radius).Range(0.001, 1000).Step(0.01f)
                     .Field("height", &CapsuleCollider::Height).Range(0, 1000).Step(0.01f));

    using Body = RigidbodyComponent;
    r.Register<Body>("Rigidbody")
        .Category("Physics")
        .Field("type", [](Body& b) -> RigidbodyType& { return b.EditData().type; }).Options({"Dynamic", "Static", "Kinematic"})
        .Field("mass", [](Body& b) -> float& { return b.EditData().mass; }).Range(0, 1000000)
        .Field("gravityScale", [](Body& b) -> float& { return b.EditData().gravityScale; }).Step(0.01f)
        .Field("friction", [](Body& b) -> float& { return b.EditData().material.Friction; }).Range(0, 10).Step(0.01f)
        .Field("restitution", [](Body& b) -> float& { return b.EditData().material.Restitution; }).Range(0, 1).Step(0.01f)
        .Field("linearDamping", [](Body& b) -> float& { return b.EditData().material.LinearDamping; }).Range(0, 1).Step(0.01f)
        .Field("angularDamping", [](Body& b) -> float& { return b.EditData().material.AngularDamping; }).Range(0, 1).Step(0.01f)
        .Field("freezeRotationX", [](Body& b) -> bool& { return b.EditData().freezeRotationX; })
        .Field("freezeRotationY", [](Body& b) -> bool& { return b.EditData().freezeRotationY; })
        .Field("freezeRotationZ", [](Body& b) -> bool& { return b.EditData().freezeRotationZ; });

    using Attach = BoneAttachmentComponent;
    r.Register<Attach>("BoneAttachment")
        .Category("Rendering")
        .Field("target", &Attach::TargetEntity)
        .Field("bone", &Attach::BoneName)
        .Field("position", &Attach::PositionOffset).Step(0.01f)
        .Field("rotation", &Attach::RotationOffset).Step(0.5f)
        .Field("scale", &Attach::ScaleMultiplier).Step(0.01f)
        .Field("active", &Attach::Active);

    r.Register<Character>("Character")
        .Category("Gameplay")
        .Field("walkSpeed", [](Character& c) -> float& { return c.GetMovementConfig().maxWalkSpeed; }).Range(0, 100)
        .Field("runSpeed", [](Character& c) -> float& { return c.GetMovementConfig().maxRunSpeed; }).Range(0, 100)
        .Field("acceleration", [](Character& c) -> float& { return c.GetMovementConfig().acceleration; }).Range(0, 1000)
        .Field("jumpForce", [](Character& c) -> float& { return c.GetMovementConfig().jumpForce; }).Range(0, 100)
        .Field("gravityScale", [](Character& c) -> float& { return c.GetMovementConfig().gravityScale; }).Step(0.01f)
        .Field("height", [](Character& c) -> float& { return c.GetPhysicsConfig().height; }).Range(0, 100).Step(0.01f)
        .Field("radius", [](Character& c) -> float& { return c.GetPhysicsConfig().radius; }).Range(0.01, 100).Step(0.01f)
        .Field("mass", [](Character& c) -> float& { return c.GetPhysicsConfig().mass; }).Range(0.01, 100000);

    using Player = PlayerController;
    r.Register<Player>("PlayerController")
        .Category("Gameplay")
        .Field("cameraDistance", [](Player& p) -> float& { return p.GetCameraConfig().targetArmLength; }).Range(0, 100).Step(0.01f)
        .Field("cameraOffset", [](Player& p) -> Vector3& { return p.GetCameraConfig().socketOffset; }).Step(0.01f)
        .Field("cameraPitch", [](Player& p) -> float& { return p.GetCameraConfig().initialPitch; }).Range(-89, 89)
        .Field("sensitivityX", [](Player& p) -> float& { return p.GetCameraConfig().sensitivityX; }).Range(0, 10).Step(0.005f)
        .Field("sensitivityY", [](Player& p) -> float& { return p.GetCameraConfig().sensitivityY; }).Range(0, 10).Step(0.005f)
        .Field("invertY", [](Player& p) -> bool& { return p.GetCameraConfig().invertY; });

    using Agent = nav::PathfindingAgentComponent;
    r.Register<Agent>("PathfindingAgent")
        .Category("Navigation")
        .Field("moveSpeed", &Agent::moveSpeed).Range(0, 100)
        .Field("turnSpeed", &Agent::turnSpeed).Range(0, 3600).Step(1.0f)
        .Field("acceleration", &Agent::acceleration).Range(0, 1000)
        .Field("stoppingDistance", &Agent::stoppingDistance).Range(0, 100).Step(0.01f)
        .Field("autoRepath", &Agent::autoRepath);

    using Obstacle = nav::NavigationObstacleComponent;
    r.Register<Obstacle>("NavigationObstacle")
        .Category("Navigation")
        .Field("size", &Obstacle::size).Step(0.01f)
        .Field("shape", &Obstacle::shape).Options({"Box", "Cylinder"})
        .Field("carve", &Obstacle::carve)
        .Field("enabled", &Obstacle::enabled);
}

}  // namespace se
