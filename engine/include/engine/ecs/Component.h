#pragma once

#include <cstdint>

namespace se {

class Scene;
class ComponentSystem;
class Entity;
class UIPainter;
struct UIEvent;
struct UIPointerEvent;
struct UIStateEvent;
struct UIScrollEvent;

/**
 * Base class for components that require lifecycle management (similar to Unity's MonoBehaviour).
 *
 * Lifecycle order:
 *   1. Awake()      - Called immediately when the component is added to an entity
 *   2. OnEnable()   - Called when the component becomes enabled
 *   3. Start()      - Called once before the first Update, after all Awake calls
 *   4. FixedUpdate()- Called at fixed timestep intervals (physics)
 *   5. Update()     - Called every frame
 *   6. LateUpdate() - Called every frame after all Update calls
 *   7. OnDisable()  - Called when the component becomes disabled
 *   8. OnDestroy()  - Called when the component is removed or entity destroyed
 */
class Component {
   public:
    virtual ~Component() = default;

    virtual void Awake() {}
    virtual void Start() {}
    virtual void Update(float dt) {}
    virtual void FixedUpdate(float dt) {}
    virtual void LateUpdate(float dt) {}
    virtual void OnEnable() {}
    virtual void OnDisable() {}
    virtual void OnDestroy() {}

    // The player used a control of the interface: this entity's, one under it, or one that names
    // this entity as its Target (engine/ui/scene/SceneUI.h).
    virtual void OnUIEvent(const UIEvent& event) {}
    // The mouse did something to an element that takes it: this entity, or one under it. Any
    // button, also on what is no control, and dragging.
    virtual void OnUIPointer(const UIPointerEvent& event) {}
    // A control, this entity's or one under it, is now over, chosen, pressed, or not.
    virtual void OnUIState(const UIStateEvent& event) {}
    // A scrolled area, this entity's or one under it, moved.
    virtual void OnUIScroll(const UIScrollEvent& event) {}
    // Draws an element of the interface, on an entity with a UIRectComponent. An editor calls it
    // too, on a component that never woke up: use only its fields.
    virtual void OnDrawUI(UIPainter& painter) {}

    bool IsEnabled() const {
        return enabled_;
    }

    void SetEnabled(bool enabled);

    bool HasStarted() const {
        return has_started_;
    }

    Entity GetEntity() const;
    
    uint32_t GetEntityID() const {
        return owner_entity_id_;
    }

    Scene* GetScene() const {
        return scene_;
    }

    template <typename T>
    T& GetComponent();

    template <typename T>
    bool HasComponent();

   protected:
    uint32_t owner_entity_id_ = 0;
    Scene*   scene_           = nullptr;
    bool     enabled_         = true;
    bool     has_started_     = false;

   private:
    friend class Scene;
    friend class ComponentSystem;
    friend class Entity;

    void Bind(uint32_t entity_id, Scene* scene) {
        owner_entity_id_ = entity_id;
        scene_           = scene;
    }

    void MarkAsStarted() {
        has_started_ = true;
    }
};

}  // namespace se
