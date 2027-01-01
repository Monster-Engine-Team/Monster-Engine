/**
 * monster_player - runs a built game: the project in the program's own folder. The editor
 * copies this program there under the game's name (tools/editor/src/CodeCompiler.h).
 */
#include <GLFW/glfw3.h>
#include <spdlog/sinks/callback_sink.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <utility>

#include "BuiltGame.h"
#include "Platform.h"
#include "TestRun.h"
#include "engine/Application.h"
#include "engine/Layer.h"
#include "engine/Log.h"
#include "engine/core/DiskCache.h"
#include "engine/renderer/BlockTextureCache.h"
#include "engine/core/GameModule.h"
#include "engine/core/Project.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SceneFile.h"
#include "engine/perf/PerfOverlay.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

mst::BuiltGame   game;
mst::TestRun     test;
std::string      failure;     // why the game cannot start
std::atomic<int> errors = 0;  // that the log got, in a test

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
        const std::string scene = test.scene.empty() ? project.startScene : test.scene;
        if (se::SceneFile::Load(*scene_, mst::FromUtf8(scene), &failure))
            se::Logger()->info("Playing {}", scene);
    }

    void OnDetach() override {
        // The scene goes while the game's code is still there.
        se::Application::Get().SetActiveScene(nullptr);
        scene_.reset();
        code_.Unload();
    }

    void OnUpdate(float dt) override {
        test.Begin();
        scene_->OnUpdate(dt);
    }

    void OnRender() override {
        if (scene_->GetActiveCamera()) {
            scene_->OnRender();
        } else if (!std::exchange(told_, true)) {
            SE_LOG_WARN("The scene has no active camera: there is nothing to show");
        }
        if (test.End()) se::Application::Get().Close();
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

// Tests leave the player's folder alone, and several run at a time, each in a folder of its own.
// The cache is the same for all: a new one means seconds of shaders to compile.
bool OpenForTest(const fs::path& game, const std::string& name) {
    if (!test.save.empty()) return se::Project::Open(game, &failure, test.save);
    if (!std::getenv("SE_CACHE_DIR")) se::DiskCache::SetDir(SavedFolder(name) / "tests" / "cache");
    for (int i = 1; i <= 32; ++i) {
        const fs::path saved = SavedFolder(name) / "tests" / std::to_string(i);
        if (failure.clear(); se::Project::Open(game, &failure, saved)) return true;
    }
    return false;
}

int Run() {
    const fs::path  folder = mst::ProgramFolder();
    std::error_code ec;
    fs::current_path(folder, ec);
    se::ProjectInfo project;
    if (!se::Project::Read(folder, project, &failure)) return 1;
    if (!mst::ReadBuiltGame(folder, game)) {
        failure = "This program runs a game that the editor built: File > Build game";
        return 1;
    }
    if (!(test.Wanted() ? OpenForTest(folder, project.name)
                        : se::Project::Open(folder, &failure, SavedFolder(project.name))))
        return 1;

    se::ApplicationSpecification spec;
    spec.Name             = project.name;
    spec.WindowWidth      = 1280;
    spec.WindowHeight     = 720;
    spec.WindowDecorated  = true;
    spec.EnableImGui      = false;
    spec.CloseOnEscape    = false;  // (Esc is the game's)
    spec.DeveloperConsole = false;
    if (test.Wanted()) {
        spec.WindowWidth  = static_cast<uint32_t>(test.width);
        spec.WindowHeight = static_cast<uint32_t>(test.height);
        // (With a frame, Windows does not let a window be larger than the screen.)
        spec.WindowDecorated = !test.Hidden();
        spec.Visible         = !test.Hidden();
        spec.FixedTimestep   = test.RealTime() ? 0.0f : 1.0f / 60.0f;
    }
    se::perf::PerfOverlay::SetVisible(false);
    if (test.cookTextures) {
        // Cooking needs the intermediate block files even when the caller is testing a cold start.
        if (se::DiskCache::GetMode() == se::DiskCache::Mode::Off) se::DiskCache::SetMode(se::DiskCache::Mode::Refresh);
        se::CookBlockTextures();
    }
    se::Application app(spec);
    if (test.Wanted()) {
        se::Logger()->sinks().push_back(std::make_shared<spdlog::sinks::callback_sink_mt>(
            [](const spdlog::details::log_msg& m) { errors += m.level >= spdlog::level::err; }));
    } else {
        glfwMaximizeWindow(app.GetWindow().GetNativeWindow());
    }
    if (!test.RealTime()) {
        app.GetWindow().SetTargetFPS(0);
        app.GetWindow().SetVSync(false);
    }
    app.PushLayer<GameLayer>();
    if (!failure.empty()) SE_LOG_ERROR("{}", failure);
    if (!failure.empty() || app.Run() != 0) return 1;
    if (test.cookTextures && !se::FinishBlockTextures()) return 3;
    return errors > 0 ? 2 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    int code = 1;
    if (test.Read({argv + 1, argv + argc}, &failure)) {
#ifdef _WIN32
        // Nobody is there to close a message. A picture has its textures, not grey ones that wait.
        // The sounds play, but nobody hears them.
        if (test.Wanted()) {
            SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
            // Overlays of other programs stay out: one of them crashes when several games start
            // together.
            PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY hooks{};
            hooks.DisableExtensionPoints = 1;
            SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &hooks, sizeof(hooks));
        }
        if (test.Hidden() && !std::getenv("SE_TEXTURE_ASYNC")) _putenv_s("SE_TEXTURE_ASYNC", "0");
        if (test.Hidden() && !std::getenv("ALSOFT_DRIVERS")) _putenv_s("ALSOFT_DRIVERS", "null");
#endif
        try {
            code = Run();
        } catch (const std::exception& e) { failure = e.what(); }
    }
    if (failure.empty()) return code;
    if (test.Wanted()) {
        std::fprintf(stderr, "%s\n", failure.c_str());
    } else {
        mst::ShowError("The game cannot start", failure);
    }
    return 1;
}
