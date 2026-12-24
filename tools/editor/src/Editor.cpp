#include "Editor.h"

#include <cmath>
#include <gtc/quaternion.hpp>

#include "engine/Log.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/animation/SkinnedModelManager.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"

namespace mst {

se::Entity Editor::Create(const std::string& name, const std::string& component,
                          const std::string& mesh) {
    auto  entity = document.Scene().CreateEntity(name);
    auto& at     = entity.GetComponent<se::TransformComponent>();
    // On tidy numbers, and a mesh on the ground, not half in it.
    const float half = mesh.empty() || mesh == "Plane" ? 0.0f : mesh == "Capsule" ? 1.0f : 0.5f;
    at.SetPosition(glm::round(newEntityAt * 2.0f) * 0.5f + se::Vector3(0.0f, half, 0.0f));
    if (component == "DirectionalLight") at.SetRotation({50, 30, 0});
    if (component == "Camera") PlaceInWorld(entity, view, true, true, false);
    if (const auto* type = se::ComponentRegistry::Get().Find(component)) {
        void* made = type->add(entity, {});
        if (!mesh.empty()) static_cast<se::MeshRenderComponent*>(made)->Mesh = mesh;
        if (component == "DirectionalLight")
            static_cast<se::DirectionalLightComponent*>(made)->Intensity = 3.0f;
        if (type->changed) type->changed(entity, made);
    }
    document.Touch();
    document.Select(entity);
    return entity;
}

se::Entity Editor::CreateFromAsset(const std::filesystem::path& file, const se::Vector3& at) {
    const std::string path = ToUtf8(file);
    // A model with bones is drawn by another component, which an Animator can move.
    const auto  skinned = se::SkinnedModelManager::Load(path);
    const bool  bones   = skinned && skinned->HasSkeleton();
    const auto* type    = se::ComponentRegistry::Get().Find(bones ? "SkinnedModel" : "Model");
    auto        entity  = document.Scene().CreateEntity(ToUtf8(file.stem()));
    entity.GetComponent<se::TransformComponent>().SetPosition(at);
    void* made                                                    = type->add(entity, {});
    *static_cast<std::string*>(type->FindField("file")->at(made)) = path;
    type->changed(entity, made);
    document.Touch();
    document.Select(entity);
    return entity;
}

void Editor::Delete(se::Entity entity) {
    if (!entity.IsValid()) return;
    document.Scene().DestroyEntity(entity);
    document.Touch();
}

void PlaceInWorld(se::Entity entity, const glm::mat4& world, bool position, bool rotation,
                  bool scale) {
    const se::Entity parent = entity.GetParent();
    const glm::mat4  local =
        parent.IsValid() ? glm::inverse(parent.ComputeWorldMatrix()) * world : world;
    const glm::vec3 size(glm::length(glm::vec3(local[0])), glm::length(glm::vec3(local[1])),
                         glm::length(glm::vec3(local[2])));
    auto&           transform = entity.GetComponent<se::TransformComponent>();
    if (position) transform.SetPosition(glm::vec3(local[3]));
    if (rotation && size.x > 1e-6f && size.y > 1e-6f && size.z > 1e-6f) {
        // Under a parent scaled unevenly the axes are no longer square to each other: the forward
        // one is kept, it is where cameras and lights look.
        const glm::vec3 z = glm::vec3(local[2]) / size.z;
        const glm::vec3 y =
            glm::normalize(glm::vec3(local[1]) - z * glm::dot(glm::vec3(local[1]), z));
        glm::vec3 angles =
            glm::degrees(glm::eulerAngles(glm::quat_cast(glm::mat3(glm::cross(y, z), y, z))));
        for (int i = 0; i < 3; ++i) angles[i] = std::round(angles[i] * 1000.0f) / 1000.0f + 0.0f;
        transform.SetRotation(angles);
    }
    if (scale) transform.SetScale(size);
}

ui::Icon IconOf(se::Entity entity) {
    const auto& types = se::ComponentRegistry::Get();
    const auto  has   = [&](const char* name) {
        const auto* type = types.Find(name);
        return type && type->get(entity);
    };
    if (has("Canvas") || has("Layout") || has("ScrollView")) return ui::Icon::Layout;
    if (has("Button") || has("Slider") || has("Toggle")) return ui::Icon::Button;
    if (has("Text") || has("InputField")) return ui::Icon::Text;
    if (has("Image")) return ui::Icon::Image;
    if (has("Sky")) return ui::Icon::Globe;
    if (has("DirectionalLight")) return ui::Icon::Light;
    if (has("Camera")) return ui::Icon::Camera;
    if (has("Character") || has("SkinnedModel")) return ui::Icon::Person;
    if (has("Model")) return ui::Icon::Model;
    if (has("MeshRenderer")) return ui::Icon::Cube;
    return ui::Icon::Empty;
}

}  // namespace mst
