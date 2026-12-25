#include "engine/ecs/Scene.h"

#include <algorithm>
#include <cmath>

#include "engine/Application.h"
#include "engine/Camera.h"
#include "engine/Log.h"
#include "engine/core/Time.h"
#include "engine/ecs/AnimationSystem.h"
#include "engine/ecs/ComponentSystem.h"
#include "engine/ecs/RenderSystem.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/physics/PhysicsSystem.h"
#include "engine/ui/scene/SceneUI.h"

namespace se {

Scene::Scene(const std::string& name, const SceneSettings& settings) : name_(name) {
    SE_LOG_INFO("Scene '{}' created", name_);
    ui_ = std::make_unique<SceneUI>();

    if (settings.RunComponents) {
        component_system_ = std::make_unique<ComponentSystem>(this);
        SE_LOG_INFO("Scene '{}' component system enabled", name_);
    }

    if (settings.EnablePhysics) {
        physics_system_ = std::make_unique<PhysicsSystem>(this);
        physics_system_->Initialize();
        
        // Register pre-tick callback to run FixedUpdate in sync with each Bullet substep
        // This ensures game logic runs at the exact same rate as physics
        physics_system_->SetPreTickCallback([this](float fixedDt) {
            if (component_system_) {
                component_system_->RunFixedUpdateOnce(fixedDt);
            }
        });
        
        SE_LOG_INFO("Scene '{}' physics enabled with synced FixedUpdate callback", name_);
    }
}

Scene::~Scene() {
    // ComponentSystem first: it calls OnDestroy on components the registry owns, so they must still
    // exist, and so must physics, which they may reference.
    if (component_system_) {
        component_system_.reset();
        SE_LOG_INFO("Scene '{}' component system shutdown", name_);
    }

    Clear();

    if (physics_system_) {
        physics_system_->Shutdown();
        SE_LOG_INFO("Scene '{}' physics shutdown", name_);
    }

    SE_LOG_INFO("Scene '{}' destroyed", name_);
}

Entity Scene::CreateEntity(const std::string& name) {
    Entity entity(registry_.create(), this);

    entity.AddComponent<TransformComponent>();
    entity.AddComponent<NameComponent>(name.empty() ? "Entity" : name);

    SE_LOG_INFO("Entity '{}' created with ID: {}", name, entity.GetID());

    return entity;
}

std::vector<Entity> Scene::GetRootEntities() {
    std::vector<Entity> roots;
    for (auto handle : registry_.view<NameComponent, TransformComponent>()) {
        const Entity e(handle, this);
        if (!e.HasParent()) roots.push_back(e);
    }
    std::sort(roots.begin(), roots.end(), ComesBefore);
    return roots;
}

bool Scene::ComesBefore(Entity a, Entity b) {
    // One that was not moved comes after those that were, by when it was made.
    const auto place = [](Entity& e) {
        Entity root = e;
        while (root.HasParent()) root = root.GetParent();
        return root.HasComponent<RootPlaceComponent>()
                   ? root.GetComponent<RootPlaceComponent>().Index
                   : UINT32_MAX;
    };
    const uint32_t first = place(a), second = place(b);
    return first != second ? first < second
                           : entt::to_entity(a.GetHandle()) < entt::to_entity(b.GetHandle());
}

void Scene::DestroyEntity(Entity entity) {
    if (!entity.IsValid() || !registry_.valid(entity.GetHandle())) {
        SE_LOG_WARN("Attempted to destroy invalid entity");
        return;
    }
    if (updating_) {
        pending_destroy_.push_back(entity);
    } else {
        DestroyNow(entity);
    }
}

namespace {
struct BeingDestroyed {};  // (its OnDestroy may ask for the entity's destruction again)
}  // namespace

void Scene::DestroyNow(Entity entity) {
    if (!registry_.valid(entity.GetHandle()) || registry_.all_of<BeingDestroyed>(entity.GetHandle())) return;
    registry_.emplace<BeingDestroyed>(entity.GetHandle());
    SE_LOG_INFO("Entity '{}' destroyed", entity.GetComponent<NameComponent>().Name);

    for (Entity child : entity.GetChildren()) DestroyNow(child);
    if (entity.HasParent()) entity.SetParent({});
    if (component_system_ && entity.HasComponent<ScriptComponent>()) {
        // (A copy: OnDestroy may add or remove components.)
        const auto components = entity.GetComponent<ScriptComponent>().components;
        for (const auto& component : components) component_system_->UnregisterComponent(component);
    }
    registry_.destroy(entity.GetHandle());
}

Entity Scene::FindEntityByName(const std::string& name) {
    auto view = registry_.view<NameComponent>();

    for (auto entity : view) {
        auto& nameComp = view.get<NameComponent>(entity);
        if (nameComp.Name == name) { return Entity(entity, this); }
    }

    SE_LOG_WARN("Entity with name '{}' not found", name);
    return Entity();
}

static void UpdateTransformRecursive(entt::registry& registry, entt::entity entity, const Matrix4& parentMatrix) {
    if (!registry.valid(entity)) return;

    // Check if entity has TransformComponent
    if (!registry.any_of<TransformComponent>(entity)) return;

    auto& transform = registry.get<TransformComponent>(entity);
    Matrix4 localMatrix = transform.GetTransform();
    transform.WorldMatrix = parentMatrix * localMatrix;

    // Propagate to children
    if (registry.any_of<RelationshipComponent>(entity)) {
        const auto& rel = registry.get<RelationshipComponent>(entity);
        for (auto child : rel.Children) {
            UpdateTransformRecursive(registry, child, transform.WorldMatrix);
        }
    }
}

void Scene::UpdateTransforms() {
    auto view = registry_.view<TransformComponent>();
    for (auto entity : view) {
        // If entity has parent, skip (it will be updated by its parent)
        if (registry_.any_of<RelationshipComponent>(entity)) {
             if (registry_.get<RelationshipComponent>(entity).Parent != entt::null) {
                 continue;
             }
        }
        
        // Root entity (no parent)
        auto& transform = view.get<TransformComponent>(entity);
        transform.WorldMatrix = transform.GetTransform(); // Local is World for root
        
        // Propagate to children if any
        if (registry_.any_of<RelationshipComponent>(entity)) {
            const auto& rel = registry_.get<RelationshipComponent>(entity);
            for (auto child : rel.Children) {
                UpdateTransformRecursive(registry_, child, transform.WorldMatrix);
            }
        }
    }
}

void Scene::OnUpdate(float deltaTime) {
    updating_ = true;
    const float realTime = deltaTime;
    deltaTime *= Time::TimeScale();

    // Process pending component starts before physics
    if (component_system_) {
        component_system_->ProcessPendingStarts();
    }
    
    // NOTE: FixedUpdate is now called via Bullet's pre-tick callback
    // This ensures game logic runs in perfect sync with each physics substep

    // Physics simulation - internally calls our FixedUpdate via pre-tick callback
    if (physics_system_) { physics_system_->Update(deltaTime); }

    // Animation system - tick all AnimatorComponents
    if (component_system_) AnimationSystem::Update(*this, deltaTime);

    // Update transforms BEFORE component Update() so components can read current WorldMatrix
    UpdateTransforms();

    // Component Update and LateUpdate (variable rate logic)
    if (component_system_) {
        ui_->Update(*this, realTime);  // (a pause menu answers while the game stands still)
        component_system_->Update(deltaTime);
        component_system_->LateUpdate(deltaTime);
    }
    
    updating_ = false;
    // (Destroying may ask for more.)
    for (size_t i = 0; i < pending_destroy_.size(); ++i) DestroyNow(pending_destroy_[i]);
    pending_destroy_.clear();

    // Update transforms AFTER logic to ensure any component changes are reflected for rendering
    UpdateTransforms();

    // Bone attachment system - must happen AFTER character world matrices are updated
    // to avoid a 1-frame lag/flickering.
    AnimationSystem::UpdateBoneAttachments(*this);

    // Update transforms again ONLY if we have attachments to ensure they are rendered correctly.
    // In a more complex engine, this would be part of a dependency-sorted update.
    UpdateTransforms();

    UpdateEntityCamera();
}

Entity Scene::GetCameraEntity() {
    for (auto [entity, transform, lens] : registry_.view<TransformComponent, CameraComponent>().each())
        if (lens.Active) return {entity, this};
    return {};
}

void Scene::SetUpCamera(Camera& camera, const Matrix4& world, const CameraComponent& lens) {
    const Vector3 forward = glm::normalize(-Vector3(world[2]));
    camera.SetPosition(Vector3(world[3]));
    camera.SetYaw(glm::degrees(std::atan2(forward.z, forward.x)));
    camera.SetPitch(glm::degrees(std::asin(glm::clamp(forward.y, -1.0f, 1.0f))));
    camera.SetZoom(lens.FieldOfView);
    camera.SetClip(lens.Near, lens.Far);
}

void Scene::UpdateEntityCamera() {
    Entity entity     = GetCameraEntity();
    entity_camera_on_ = entity.IsValid();
    if (!entity_camera_on_) return;
    if (!entity_camera_) entity_camera_ = std::make_unique<Camera>();
    SetUpCamera(*entity_camera_, entity.GetComponent<TransformComponent>().WorldMatrix, entity.GetComponent<CameraComponent>());
}

void Scene::OnRender(const Camera& camera, float aspectRatio) {
    RenderSystem::Render(*this, camera, aspectRatio);

    if (physics_system_) { physics_system_->RenderDebug(camera); }
}

void Scene::OnRender() {
    const Camera* camera = GetActiveCamera();
    if (!camera) {
        SE_LOG_WARN("Scene::OnRender() called but no active camera set!");
        return;
    }

    auto& window      = Application::Get().GetWindow();
    float aspectRatio = static_cast<float>(window.GetWidth()) / static_cast<float>(window.GetHeight());

    OnRender(*camera, aspectRatio);
    ui_->Draw(*this);
}

void Scene::Clear() {
    SE_LOG_INFO("Clearing scene '{}'", name_);
    if (component_system_) component_system_->Clear();
    pending_destroy_.clear();
    registry_.clear();
    entity_camera_on_ = false;
    if (physics_system_) physics_system_->FlushPendingBodies();
}

}  // namespace se
