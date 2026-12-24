#include "engine/ecs/ComponentSystem.h"

#include <algorithm>

#include "engine/Log.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/Scene.h"

namespace se {

ComponentSystem::ComponentSystem(Scene* scene) : scene_(scene) {
    SE_LOG_INFO("ComponentSystem initialized");
}

ComponentSystem::~ComponentSystem() {
    SE_LOG_INFO("ComponentSystem shutting down with {} active components",
                active_components_.size());

    Clear();
}

void ComponentSystem::Clear() {
    // OnDestroy may remove components: go through copies, and keep all of them alive.
    std::vector<std::shared_ptr<Component>> alive;
    for (auto [entity, script] : scene_->GetRegistry().view<ScriptComponent>().each())
        alive.insert(alive.end(), script.components.begin(), script.components.end());
    const std::vector<Component*> active  = std::move(active_components_);
    const std::vector<Component*> pending = std::move(pending_start_);
    active_components_.clear(), pending_start_.clear();
    pending_register_.clear(), pending_unregister_.clear();
    for (const auto* list : {&active, &pending})
        for (auto* component : *list) component->OnDestroy();
}

void ComponentSystem::ProcessPendingStarts() {
    if (pending_start_.empty()) return;

    std::vector<Component*> to_start = std::move(pending_start_);
    pending_start_.clear();
    is_updating_ = true;

    for (auto* component : to_start) {
        if (!component) continue;

        if (component->IsEnabled()) {
            component->OnEnable();
            component->Start();
            component->MarkAsStarted();
            SE_LOG_INFO("Component started for entity {}", component->GetEntityID());
        }

        active_components_.push_back(component);
    }
    EndLoop();
}

void ComponentSystem::Update(float dt) {
    is_updating_ = true;

    for (auto* component : active_components_) {
        if (component && component->IsEnabled() && component->HasStarted()) {
            component->Update(dt);
        }
    }

    EndLoop();
}

void ComponentSystem::EndLoop() {
    is_updating_ = false;
    // (Moved out first: OnDestroy may add or remove components.)
    const auto added   = std::move(pending_register_);
    const auto removed = std::move(pending_unregister_);
    pending_register_.clear(), pending_unregister_.clear();
    for (auto* component : added) RegisterComponent(component);
    for (const auto& component : removed) UnregisterComponent(component);
}

void ComponentSystem::FixedUpdate(float dt) {
    fixed_time_accumulator_ += dt;

    while (fixed_time_accumulator_ >= FIXED_TIMESTEP) {
        RunFixedUpdateOnce(FIXED_TIMESTEP);
        fixed_time_accumulator_ -= FIXED_TIMESTEP;
    }
}

void ComponentSystem::RunFixedUpdateOnce(float dt) {
    // Called by Bullet's pre-tick callback - runs FixedUpdate exactly once
    // No accumulator needed since Bullet already manages the fixed timestep
    is_updating_ = true;
    for (auto* component : active_components_) {
        if (component && component->IsEnabled() && component->HasStarted()) {
            component->FixedUpdate(dt);
        }
    }
    EndLoop();
}

void ComponentSystem::LateUpdate(float dt) {
    is_updating_ = true;
    for (auto* component : active_components_) {
        if (component && component->IsEnabled() && component->HasStarted()) {
            component->LateUpdate(dt);
        }
    }
    EndLoop();
}

void ComponentSystem::RegisterComponent(Component* component) {
    if (!component) return;

    if (is_updating_) {
        pending_register_.push_back(component);
        return;
    }

    auto it_active = std::find(active_components_.begin(), active_components_.end(), component);
    if (it_active != active_components_.end()) return;

    auto it_pending = std::find(pending_start_.begin(), pending_start_.end(), component);
    if (it_pending != pending_start_.end()) return;

    pending_start_.push_back(component);
    SE_LOG_INFO("Component registered for entity {}, pending start", component->GetEntityID());
}

void ComponentSystem::UnregisterComponent(std::shared_ptr<Component> component) {
    if (!component) return;

    if (is_updating_) {
        pending_unregister_.push_back(std::move(component));
        return;
    }

    if (component->IsEnabled()) {
        component->OnDisable();
    }
    component->OnDestroy();

    auto it = std::find(active_components_.begin(), active_components_.end(), component.get());
    if (it != active_components_.end()) { active_components_.erase(it); }

    auto it_pending = std::find(pending_start_.begin(), pending_start_.end(), component.get());
    if (it_pending != pending_start_.end()) { pending_start_.erase(it_pending); }

    SE_LOG_INFO("Component unregistered for entity {}", component->GetEntityID());
}

}  // namespace se
