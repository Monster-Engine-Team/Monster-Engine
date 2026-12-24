/**
 * monster_player - runs an exported game: the project in the program's own folder. The editor
 * copies this program there under the game's name (tools/editor/src/Exporter.h).
 */
#include <GLFW/glfw3.h>

#include <cstdlib>
#include <exception>
#include <memory>
#include <utility>

#include "ExportedGame.h"
#include "Platform.h"
#include "engine/Application.h"
#include "engine/Layer.h"
#include "engine/Log.h"
#include "engine/core/GameModule.h"
#include "engine/core/Project.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SceneFile.h"

namespace fs = std::filesystem;

namespace {

mst::ExportedGame game;
std::string       failure;  // why the game cannot start

class GameLayer : public se::Layer {
   public:
    GameLayer() : Layer("Game") {}

    void OnAttach() override {
        const auto& project = se::Project::Info();
        if (!game.code.empty()) {
            const fs::path  code = se::Project::Root() / mst::FromUtf8(game.code);
            std::error_code ec;
            if (!fs::exists(code, ec)) {
                failure = game.code + " is missing from the game's folder";
                return;
            }
            if (!code_.Load(code, {}, project.name, &failure)) return;
        }
        scene_ = std::make_unique<se::Scene>(project.name);
        // Active before its components wake up: they may ask the application for it.
        se::Application::Get().SetActiveScene(scene_.get());
        if (se::SceneFile::Load(*scene_, mst::FromUtf8(project.startScene), &failure))
            se::Logger()->info("Playing {}", project.startScene);
    }

    void OnDetach() override {
        // The scene goes while the game's code is still there.
        se::Application::Get().SetActiveScene(nullptr);
        scene_.reset();
        code_.Unload();
    }

    void OnUpdate(float dt) override {
        scene_->OnUpdate(dt);
    }

    void OnRender() override {
        if (scene_->GetActiveCamera()) {
            scene_->OnRender();
        } else if (!std::exchange(told_, true)) {
            SE_LOG_WARN("The scene has no active camera: there is nothing to show");
        }
    }

   private:
    se::GameModule             code_;
    std::unique_ptr<se::Scene> scene_;
    bool                       told_ = false;
};

// Where this player's cache, logs and settings go. The game's own folder may be read-only.
fs::path SavedFolder(const std::string& name) {
#ifdef _WIN32
    if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA"); local && *local)
        return fs::path(local) / name;
#endif
    return {};
}

int Run() {
    const fs::path  folder = mst::ProgramFolder();
    std::error_code ec;
    fs::current_path(folder, ec);
    se::ProjectInfo project;
    if (!se::Project::Read(folder, project, &failure)) return 1;
    if (!mst::ReadExportedGame(folder, game)) {
        failure = "This program runs a game that the editor exported: File > Export game";
        return 1;
    }
    if (!se::Project::Open(folder, &failure, SavedFolder(project.name))) return 1;

    se::ApplicationSpecification spec;
    spec.Name             = project.name;
    spec.WindowWidth      = 1280;
    spec.WindowHeight     = 720;
    spec.WindowDecorated  = true;
    spec.EnableImGui      = false;
    spec.CloseOnEscape    = false;  // (Esc is the game's)
    spec.DeveloperConsole = false;
    se::Application app(spec);
    glfwMaximizeWindow(app.GetWindow().GetNativeWindow());
    app.PushLayer<GameLayer>();
    if (!failure.empty()) SE_LOG_ERROR("{}", failure);
    return failure.empty() ? app.Run() : 1;
}

}  // namespace

int main() {
    int code = 1;
    try {
        code = Run();
    } catch (const std::exception& e) { failure = e.what(); }
    if (!failure.empty()) mst::ShowError("The game cannot start", failure);
    return failure.empty() ? code : 1;
}
