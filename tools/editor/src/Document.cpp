#include "Document.h"

#include <algorithm>
#include <unordered_map>

#include "Platform.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Time.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/InputManager.h"
#include "engine/resources/MapLoader.h"

namespace mst {
namespace {

constexpr size_t kMaxSteps = 200;

std::unique_ptr<se::Scene> EditScene() {
    return std::make_unique<se::Scene>(
        "Editor", se::SceneSettings{.EnablePhysics = false, .RunComponents = false});
}

}  // namespace

Document::Document() {
    New();
}

Document::~Document() {
    Stop();
    se::Application::Get().SetActiveScene(nullptr);
}

void Document::Show() {
    se::Application::Get().SetActiveScene(&Scene());
}

void Document::Edit(std::unique_ptr<se::Scene> scene) {
    selected_   = {};
    edit_       = std::move(scene);
    editNumber_ = ++lastNumber_;
    Show();
}

void Document::Reset(std::unique_ptr<se::Scene> scene) {
    Stop();
    Edit(std::move(scene));
    touched_ = false;
    history_.assign(1, Take());
    at_    = 0;
    saved_ = history_[0].text;
}

void Document::New() {
    auto  scene  = EditScene();
    auto& types  = se::ComponentRegistry::Get();
    auto  light  = scene->CreateEntity("Directional Light");
    auto& sun    = light.GetComponent<se::TransformComponent>();
    auto  camera = scene->CreateEntity("Main Camera");
    auto& eye    = camera.GetComponent<se::TransformComponent>();
    auto  ground = scene->CreateEntity("Ground");
    static_cast<se::DirectionalLightComponent*>(types.Find("DirectionalLight")->add(light, {}))
        ->Intensity = 3.0f;
    types.Find("Sky")->add(scene->CreateEntity("Sky"), {});
    types.Find("Camera")->add(camera, {});
    sun.SetPosition({0, 6, 0}), sun.SetRotation({50, 30, 0});
    eye.SetPosition({0, 3, 9}), eye.SetRotation({-12, 0, 0});

    const auto* mesh                                    = types.Find("MeshRenderer");
    void*       plane                                   = mesh->add(ground, {});
    static_cast<se::MeshRenderComponent*>(plane)->Mesh  = "Cube";
    static_cast<se::MeshRenderComponent*>(plane)->Color = {0.5f, 0.52f, 0.55f, 1.0f};
    mesh->changed(ground, plane);
    ground.GetComponent<se::TransformComponent>().SetPosition({0, -0.25f, 0});
    ground.GetComponent<se::TransformComponent>().SetScale({20, 0.5f, 20});
    types.Find("BoxCollider")->add(ground, {});
    types.Find("Rigidbody")->add(ground, [](void* body) {
        se::ComponentRegistry::Get()
            .Find("Rigidbody")
            ->FindField("type")
            ->SetInt(body, 1);  // static
    });

    path_.clear();
    Reset(std::move(scene));
}

bool Document::Open(const std::filesystem::path& path, std::string* error) {
    auto scene = EditScene();
    if (path.extension() == ".mstmap") {
        if (!se::MapLoader::Load(*scene, path).success) {
            if (error) *error = "cannot read " + ToUtf8(path);
            return false;
        }
        path_.clear();
        Reset(std::move(scene));
        saved_.clear();  // (not a scene file yet)
        return true;
    }
    if (!se::SceneFile::Load(*scene, path, error)) return false;
    path_ = path;
    Reset(std::move(scene));
    return true;
}

bool Document::Save(const std::filesystem::path& path, std::string* error) {
    Commit();
    if (!se::SceneFile::Save(*edit_, path, error)) return false;
    path_  = path;
    saved_ = history_[at_].text;
    return true;
}

std::string Document::Name() const {
    return path_.empty() ? "untitled" : ToUtf8(path_.stem());
}

se::Entity Document::Selected() const {
    const auto& scene = play_ ? *play_ : *edit_;
    const bool  alive = selected_.IsValid() &&
                       const_cast<se::Scene&>(scene).GetRegistry().valid(selected_.GetHandle());
    return alive ? selected_ : se::Entity();
}

void Document::Select(se::Entity entity) {
    selected_ = entity;
    if (play_ || touched_) return;
    // Undoing the next change comes back to this state: with what is selected now.
    const auto order       = se::SceneFile::InOrder(*edit_);
    const auto it          = std::find(order.begin(), order.end(), entity);
    history_[at_].selected = it == order.end() ? 0 : static_cast<int>(it - order.begin()) + 1;
}

Document::Snapshot Document::Take() {
    std::vector<se::Entity> order;
    Snapshot                now;
    now.text      = se::SceneFile::Write(Scene(), &order);
    const auto it = std::find(order.begin(), order.end(), Selected());
    now.selected  = it == order.end() ? 0 : static_cast<int>(it - order.begin()) + 1;
    return now;
}

void Document::EndFrame(bool stillChanging) {
    if (touched_ && !stillChanging) Commit();
}

void Document::Commit() {
    if (!touched_ || play_) return;
    touched_     = false;
    Snapshot now = Take();
    if (now.text == history_[at_].text) return;
    history_.resize(at_ + 1);
    history_.push_back(std::move(now));
    if (history_.size() > kMaxSteps) history_.erase(history_.begin());
    at_ = history_.size() - 1;
}

void Document::Restore(const Snapshot& snapshot) {
    auto                    scene = EditScene();
    std::vector<se::Entity> order;
    std::string             error;
    if (!se::SceneFile::Read(*scene, snapshot.text, &error, &order)) {
        SE_LOG_ERROR("Cannot go back to that state: {}", error);
        return;
    }
    Edit(std::move(scene));
    if (snapshot.selected > 0) selected_ = order[static_cast<size_t>(snapshot.selected) - 1];
}

void Document::Undo() {
    Commit();
    if (play_ || at_ == 0) return;
    --at_;
    Restore(history_[at_]);
}

void Document::Redo() {
    Commit();
    if (!CanRedo()) return;
    ++at_;
    Restore(history_[at_]);
}

se::Entity Document::Duplicate(se::Entity source) {
    if (!source.IsValid()) return {};
    auto&                                        scene = Scene();
    auto&                                        types = se::ComponentRegistry::Get().All();
    std::unordered_map<entt::entity, se::Entity> copies;

    // Entities and data first, then what refers to other copies, then the behaviours.
    const auto make = [&](const auto& self, se::Entity from, se::Entity parent) -> se::Entity {
        se::Entity to = scene.CreateEntity(from.GetComponent<se::NameComponent>().Name);
        if (parent.IsValid()) to.SetParent(parent);
        copies[from.GetHandle()] = to;
        if (from.HasComponent<se::UnknownComponents>())
            to.AddComponent<se::UnknownComponents>(from.GetComponent<se::UnknownComponents>());
        for (se::Entity child : from.GetChildren()) self(self, child, to);
        return to;
    };
    const se::Entity copy = make(make, source, source.GetParent());

    const auto fill = [&](const se::ComponentType& type, void* from, void* to) {
        se::SceneFile::ReadComponent(type, to, se::SceneFile::WriteComponent(type, from));
        for (const auto& field : type.fields) {
            if (field.type != se::FieldType::Entity) continue;
            const auto target                       = *static_cast<se::Entity*>(field.at(from));
            const auto it                           = copies.find(target.GetHandle());
            *static_cast<se::Entity*>(field.at(to)) = it == copies.end() ? target : it->second;
        }
    };
    for (const bool behaviour : {false, true}) {
        for (const auto& [handle, to] : copies) {
            const se::Entity from(handle, &scene);
            for (const auto& type : types) {
                if (type->behaviour != behaviour) continue;
                if (!type->get(from)) continue;
                void* made = type->add(to, [&](void* fresh) {
                    if (behaviour) fill(*type, type->get(from), fresh);
                });
                if (!behaviour)
                    fill(*type, type->get(from), made);  // (asked again: adding may move the data)
            }
        }
        if (!behaviour)
            for (const auto& [handle, to] : copies)
                for (const auto& type : types)
                    if (void* c = type->behaviour || !type->changed ? nullptr : type->get(to))
                        type->changed(to, c);
    }
    Touch();
    return copy;
}

void Document::Play() {
    if (play_) return;
    Commit();
    const Snapshot          now   = Take();
    auto                    scene = std::make_unique<se::Scene>("Play");
    std::vector<se::Entity> order;
    std::string             error;
    se::Time::SetTimeScale(1.0f);
    // Active before its components wake up: they may ask the application for it.
    se::Application::Get().SetActiveScene(scene.get());
    if (!se::SceneFile::Read(*scene, now.text, &error, &order)) {
        SE_LOG_ERROR("Cannot play: {}", error);
        Show();
        return;
    }
    history_[at_].selected = now.selected;
    play_                  = std::move(scene);
    playNumber_            = ++lastNumber_;
    selected_ = now.selected > 0 ? order[static_cast<size_t>(now.selected) - 1] : se::Entity();
    paused_ = step_ = false;
    se::Logger()->info("Playing '{}'", Name());
}

void Document::Stop() {
    if (!play_) return;
    play_.reset();
    paused_ = step_ = false;
    se::Time::SetTimeScale(1.0f);
    // The game may have locked the cursor, through the engine or straight at the window.
    se::InputManager::Get().SetCursorMode(se::CursorMode::Normal);
    glfwSetInputMode(se::Application::Get().GetWindow().GetNativeWindow(), GLFW_CURSOR,
                     GLFW_CURSOR_NORMAL);
    // Back to the entity that was selected before: the edited scene did not change meanwhile.
    const auto order = se::SceneFile::InOrder(*edit_);
    const int  id    = history_[at_].selected;
    selected_ = id > 0 && id <= static_cast<int>(order.size()) ? order[static_cast<size_t>(id) - 1]
                                                               : se::Entity();
    Show();
    se::Logger()->info("Stopped");
}

void Document::Update(float dt) {
    if (play_ && paused_ && !step_) return;
    Scene().OnUpdate(step_ ? 1.0f / 60.0f : dt);
    step_ = false;
}

void Document::LetGo() {
    Stop();
    Commit();
    letGo_ = Take();
    Edit(EditScene());
}

void Document::TakeBack() {
    Restore(letGo_);
    // Fields may have come or gone with the new code: that is not an edit of the user's.
    const bool unsaved = history_[at_].text != saved_;
    history_[at_].text = Take().text;
    if (!unsaved) saved_ = history_[at_].text;
}

}  // namespace mst
