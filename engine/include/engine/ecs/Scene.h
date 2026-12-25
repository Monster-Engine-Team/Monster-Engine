#pragma once

#include <entt.hpp>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "engine/ecs/Entity.h"

// Forward declaration
class Camera;

namespace se {

class Component;
class ComponentSystem;
class PhysicsSystem;
class SceneUI;
struct ScriptComponent;
struct CameraComponent;

struct SceneSettings {
    bool EnablePhysics = true;
    // Off in an editor: components are held with their fields, and none of their functions is called.
    bool RunComponents = true;
};

class Scene {
   public:
    Scene(const std::string& name = "Untitled Scene", const SceneSettings& settings = {});
    ~Scene();

    // Disable copy
    Scene(const Scene&)            = delete;
    Scene& operator=(const Scene&) = delete;

    // Allow move
    Scene(Scene&&)            = default;
    Scene& operator=(Scene&&) = default;

    Entity CreateEntity(const std::string& name = "Entity");
    // With its children. During OnUpdate it goes at the end of the components' updates.
    void DestroyEntity(Entity entity);

    // The entities without a parent, in order: as created, or as Entity::SetSiblingIndex put them.
    std::vector<Entity> GetRootEntities();
    // Whether the root that `a` is under comes before that of `b`.
    static bool ComesBefore(Entity a, Entity b);

    template <typename... Components>
    auto GetAllEntitiesWith() {
        return registry_.view<Components...>();
    }

    Entity FindEntityByName(const std::string& name);

    const std::string& GetName() const {
        return name_;
    }

    // `deltaTime` is the frame's real time. The game goes on by that times Time::TimeScale(), and
    // the interface by all of it.
    void OnUpdate(float deltaTime);
    
    // Render with explicit camera
    void OnRender(const Camera& camera, float aspectRatio);
    
    // Render using the active camera (if set)
    void OnRender();

    void Clear();

    size_t GetEntityCount() const {
        return registry_.storage<entt::entity>()->size();
    }

    // Active camera management
    void SetActiveCamera(Camera* camera) {
        active_camera_ = camera;
    }
    // The camera set, else that of the first active CameraComponent (as of the last OnUpdate), else null.
    Camera* GetActiveCamera() {
        return active_camera_ ? active_camera_ : entity_camera_on_ ? entity_camera_.get() : nullptr;
    }
    const Camera* GetActiveCamera() const {
        return const_cast<Scene*>(this)->GetActiveCamera();
    }

    // The entity whose CameraComponent the game looks through: the first active one. Invalid: none.
    Entity GetCameraEntity();
    // Sets a camera to look from that place in the world with that lens.
    static void SetUpCamera(Camera& camera, const Matrix4& world, const CameraComponent& lens);

    // Physics access - returns nullptr if physics not enabled
    PhysicsSystem* GetPhysicsSystem() {
        return physics_system_.get();
    }
    const PhysicsSystem* GetPhysicsSystem() const {
        return physics_system_.get();
    }
    bool HasPhysics() const {
        return physics_system_ != nullptr;
    }

    // Component system access (manages lifecycle of Component-derived scripts)
    ComponentSystem* GetComponentSystem() {
        return component_system_.get();
    }
    const ComponentSystem* GetComponentSystem() const {
        return component_system_.get();
    }

    // The scene's screens (engine/ui/scene/UIComponents.h).
    SceneUI& GetUI() {
        return *ui_;
    }

    entt::registry& GetRegistry() {
        return registry_;
    }
    const entt::registry& GetRegistry() const {
        return registry_;
    }

   private:
    void UpdateTransforms();
    void UpdateEntityCamera();
    void DestroyNow(Entity entity);
    
    std::string    name_;
    entt::registry registry_;
    Camera*        active_camera_ = nullptr;

    std::unique_ptr<Camera> entity_camera_;  // follows a CameraComponent
    bool                    entity_camera_on_ = false;

    bool                updating_ = false;
    std::vector<Entity> pending_destroy_;

    // Systems owned by Scene
    std::unique_ptr<PhysicsSystem> physics_system_;
    std::unique_ptr<ComponentSystem> component_system_;
    std::unique_ptr<SceneUI> ui_;

    friend class Entity;
    friend class RenderSystem;
};

}  // namespace se

// Include template implementations
#include "engine/ecs/SceneTemplates.h"