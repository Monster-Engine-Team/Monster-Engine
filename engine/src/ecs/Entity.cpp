#include "engine/ecs/Entity.h"

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/Log.h"
#include <algorithm>

namespace se {

void Entity::AttachComponent(const std::shared_ptr<Component>& component) {
    if (!IsValid() || !component) {
        SE_LOG_WARN("Cannot add a component to an invalid entity");
        return;
    }
    component->Bind(GetID(), scene_);
    ComponentSystem* system = scene_->GetComponentSystem();
    if (system) component->Awake();
    // (After Awake, which may add components of its own.)
    scene_->registry_.get_or_emplace<ScriptComponent>(entityHandle_).components.push_back(component);
    if (system) system->RegisterComponent(component.get());
}

void Entity::DetachComponent(Component* component) {
    if (!component || !HasComponent<ScriptComponent>()) return;
    auto&      components = GetComponent<ScriptComponent>().components;
    const auto it = std::find_if(components.begin(), components.end(), [component](const auto& c) { return c.get() == component; });
    if (it == components.end()) return;
    const std::shared_ptr<Component> removed = *it;
    components.erase(it);
    if (auto* system = scene_->GetComponentSystem()) system->UnregisterComponent(removed);
}

void Entity::SetParent(Entity parent) {
    if (!IsValid()) {
        SE_LOG_WARN("Cannot SetParent on invalid entity");
        return;
    }

    // Check circular dependency? (Skipped for simplicity, be careful)
    
    // Check if parent is valid and in same scene (if parent is not null)
    if (parent && (parent.GetScene() != scene_)) {
        SE_LOG_ERROR("Cannot set parent from a different scene");
        return;
    }

    // Get or create relationship component for this entity
    if (!HasComponent<RelationshipComponent>()) {
        AddComponent<RelationshipComponent>();
    }
    auto& rel = GetComponent<RelationshipComponent>();

    // If current parent is same as new parent, do nothing
    if ((entt::entity)parent == rel.Parent) {
        return;
    }

    // 1. Unlink from old parent
    if (rel.Parent != entt::null) {
        Entity oldParent(rel.Parent, scene_);
        if (oldParent.IsValid() && oldParent.HasComponent<RelationshipComponent>()) {
            auto& oldChildren = oldParent.GetComponent<RelationshipComponent>().Children;
            oldChildren.erase(std::remove(oldChildren.begin(), oldChildren.end(), entityHandle_), oldChildren.end());
        }
    }

    // 2. Set new parent
    rel.Parent = (entt::entity)parent;
    if (HasComponent<RootPlaceComponent>()) RemoveComponent<RootPlaceComponent>();

    // 3. Link to new parent
    if (parent) {
        if (!parent.HasComponent<RelationshipComponent>()) {
            parent.AddComponent<RelationshipComponent>();
        }
        parent.GetComponent<RelationshipComponent>().Children.push_back(entityHandle_);
    }
}

Entity Entity::GetParent() const {
    if (!IsValid() || !HasComponent<RelationshipComponent>()) {
        return Entity();
    }
    return Entity(GetComponent<RelationshipComponent>().Parent, scene_);
}

size_t Entity::GetSiblingIndex() const {
    if (!IsValid()) return 0;
    if (!HasParent()) {
        const auto roots = scene_->GetRootEntities();
        return static_cast<size_t>(std::find(roots.begin(), roots.end(), *this) - roots.begin());
    }
    const auto& all = GetParent().GetComponent<RelationshipComponent>().Children;
    return static_cast<size_t>(std::find(all.begin(), all.end(), entityHandle_) - all.begin());
}

void Entity::SetSiblingIndex(size_t index) {
    if (!IsValid()) return;
    if (!HasParent()) {
        auto roots = scene_->GetRootEntities();
        std::erase(roots, *this);
        roots.insert(roots.begin() + static_cast<std::ptrdiff_t>(std::min(index, roots.size())),
                     *this);
        for (size_t i = 0; i < roots.size(); ++i)
            scene_->registry_.emplace_or_replace<RootPlaceComponent>(roots[i].GetHandle(),
                                                                     static_cast<uint32_t>(i));
        return;
    }
    auto& all = GetParent().GetComponent<RelationshipComponent>().Children;
    all.erase(std::remove(all.begin(), all.end(), entityHandle_), all.end());
    all.insert(all.begin() + static_cast<std::ptrdiff_t>(std::min(index, all.size())), entityHandle_);
}

std::vector<Entity> Entity::GetChildren() const {
    std::vector<Entity> children;
    if (!IsValid() || !HasComponent<RelationshipComponent>()) {
        return children;
    }

    const auto& rel = GetComponent<RelationshipComponent>();
    children.reserve(rel.Children.size());
    for (auto handle : rel.Children) {
        children.emplace_back(handle, scene_);
    }
    return children;
}

bool Entity::HasParent() const {
    if (!IsValid() || !HasComponent<RelationshipComponent>()) return false;
    return GetComponent<RelationshipComponent>().Parent != entt::null;
}

bool Entity::HasChildren() const {
    if (!IsValid() || !HasComponent<RelationshipComponent>()) return false;
    return !GetComponent<RelationshipComponent>().Children.empty();
}

glm::mat4 Entity::ComputeWorldMatrix() const {
    if (!IsValid() || !HasComponent<TransformComponent>()) {
        return glm::mat4(1.0f);
    }
    
    const auto& transform = GetComponent<TransformComponent>();
    glm::mat4 localMatrix = transform.GetTransform();
    
    if (HasParent()) {
        Entity parent = GetParent();
        if (parent.IsValid()) {
            glm::mat4 parentWorld = parent.ComputeWorldMatrix();
            return parentWorld * localMatrix;
        }
    }
    
    // Root entity - local is world
    return localMatrix;
}

}  // namespace se