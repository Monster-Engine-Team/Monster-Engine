#include "EditorLayer.h"

#include <ImGuizmo.h>
#include <Version.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include "CodeEditor.h"
#include "EngineFolder.h"
#include "McpSetup.h"
#include "ProjectList.h"
#include "engine/core/ServiceLocator.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Build.h"
#include "engine/core/Project.h"
#include "engine/debug/DebugTools.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/gfx/VkGl.h"
#include "engine/input/InputManager.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {

namespace {

// The user's own, for every project.
fs::path LayoutsFolder() {
    return UserDataFolder() / "layouts";
}

std::vector<fs::path> SavedLayouts() {
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::directory_iterator it(LayoutsFolder(), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".ini") files.push_back(it->path());
    std::sort(files.begin(), files.end());
    return files;
}

void CodeEditorMenu() {
    if (!ImGui::BeginMenu("Code editor")) return;
    ImGui::TextDisabled("%s", CodeEditorName().c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Find VS Code")) SetCodeEditor({});
    if (ImGui::MenuItem("Choose a program...")) {
        const auto files = PickFiles("Code editor", {"Programs", ".exe"}, {});
        if (!files.empty()) SetCodeEditor(files.front());
    }
    ImGui::EndMenu();
}

// The size of screen last chosen in this project, by this user.
fs::path ScreenFile() {
    return se::Project::Root() / "saved" / "screen.txt";
}

se::Vector2 KeptScreen() {
    float         width = 0.0f, height = 0.0f;
    std::ifstream in(ScreenFile());
    const bool    good = in >> width >> height && width >= 64.0f && height >= 64.0f &&
                      width <= 8192.0f && height <= 8192.0f;
    return good ? se::Vector2(std::floor(width), std::floor(height)) : se::Vector2(0.0f);
}

void KeepScreen(const se::Vector2& size) {
    std::error_code ec;
    if (size.x <= 0.0f) {
        fs::remove(ScreenFile(), ec);
        return;
    }
    fs::create_directories(ScreenFile().parent_path(), ec);
    std::ofstream(ScreenFile()) << size.x << ' ' << size.y << '\n';
}

}  // namespace

void EditorLayer::OnAttach() {
    console_ = std::make_unique<ConsolePanel>();
    editor_  = std::make_unique<Editor>();
#if SE_ENABLE_DEBUG_TOOLS
    se::debug::DebugToolsManager::Get().SetVisible(false);  // (its windows would cover the panels)
#endif
    editor_->game.loaded    = [this](const auto& module) { editor_->extensions.Load(module); };
    editor_->game.unloading = [this] { editor_->extensions.Unload(); };
    editor_->game.LoadAtStart();
    editor_->openScene = [this](const fs::path& path) {
        IfSaved([this, path] {
            std::string error;
            if (!editor_->document.Open(path, &error)) SE_LOG_ERROR("{}", error);
        });
    };

    editor_->openGraph = [this](const fs::path& path) { animation_.Open(*editor_, path); };
    editor_->saveScene = [this](const fs::path& path, std::string* error) {
        return SaveTo(path, error);
    };

    editor_->debug.AddCommand();
    editor_->screen         = KeptScreen();
    const std::string start = se::Project::Info().startScene;
    std::error_code   ec;
    std::string       error;
    if (!start.empty() && fs::exists(FromUtf8(start), ec) &&
        !editor_->document.Open(FromUtf8(start), &error))
        SE_LOG_ERROR("{}", error);

    se::Application::Get().SetCloseGuard([this] {
        if (!editor_->document.Unsaved() && !animation_.Unsaved()) return true;
        Quit();
        return false;
    });
    // A project of an older engine is this one's from now on.
    if (OlderVersion(se::Project::Info().engineVersion, SIMPLEENGINE_VERSION_STRING) &&
        !se::Project::SetStartScene(se::Project::Info().startScene, &error))
        SE_LOG_ERROR("{}", error);
    se::Logger()->info("Project '{}' open", se::Project::Info().name);
    remote_ = std::make_unique<Remote>(*editor_, viewport_, interface_, animation_, *console_);
    if (Remote::Wanted()) remote_->Start();
    guide_.actions["mcp"]  = [] { return McpSetup(se::Project::Root()); };
    guide_.actions["docs"] = [] {
        ShowInFolder(EngineFolder() / "docs" / "Wiki.md");
        return std::string();
    };
}

void EditorLayer::OnDetach() {
    remote_.reset();
    // The scenes go while the game's code is still there.
    if (editor_) editor_->extensions.Unload(), editor_->document.LetGo();
    editor_.reset();
    console_.reset();
}

void EditorLayer::OnUpdate(float dt) {
    // Back from another program: a picture may have been changed there.
    const bool active = glfwGetWindowAttrib(se::Application::Get().GetWindow().GetNativeWindow(),
                                            GLFW_FOCUSED) != 0;
    if (active && !std::exchange(active_, active)) se::SceneUI::ReloadImages();
    active_ = active;
    const bool building = editor_->build.Running();
    editor_->game.Update(editor_->document,
                         building || ImGui::IsAnyItemActive() || ImGui::IsAnyMouseDown());
    if (active && !building && !editor_->document.Playing()) editor_->game.CompileIfChanged();
    if (editor_->build.Update(LogBuild) && std::exchange(showBuild_, false) &&
        editor_->build.Ended() == GameBuild::Result::Done)
        ShowInFolder(editor_->build.Program());
    if (auto next = std::exchange(editor_->next, nullptr)) next();
    remote_->Update();
    editor_->previews.Update();
    PictureOfScene(dt);
    Title();
    // The game hears the keys only while its picture has the focus.
    auto&      input      = se::InputManager::Get();
    const bool suppressed = input.IsInputSuppressed();
    if (editor_->document.Playing() && !viewport_.Focused() && !editor_->gameHasKeys)
        input.SetInputSuppressed(true);
    editor_->document.Update(dt);
    input.SetInputSuppressed(suppressed);
}

void EditorLayer::OnRender() {
    viewport_.Render(*editor_);
    interface_.Render(*editor_);
}

void EditorLayer::Title() {
    const auto& document = editor_->document;
    std::string title    = se::Project::Info().name + " - " + document.Name() +
                        (document.Unsaved() ? "*" : "") + " - Monster Editor";
    if (title == title_) return;
    title_ = title;
    glfwSetWindowTitle(se::Application::Get().GetWindow().GetNativeWindow(), title_.c_str());
}

void EditorLayer::KeepPicture() {
    if (editor_->debug.Changes(se::ServiceLocator::Get().GetSceneRenderer())) return;
    std::vector<uint8_t> rgba;
    int                  width = 0, height = 0;
    if (viewport_.Pixels(rgba, width, height))
        editor_->previews.Keep(editor_->document.Path(), rgba, width, height);
}

// A scene that was never saved here gets its picture a moment after it is opened.
void EditorLayer::PictureOfScene(float dt) {
    const auto& document = editor_->document;
    if (document.Playing()) return;
    if (std::exchange(pictured_, document.Number()) != document.Number()) sinceOpen_ = 0.0f;
    if (sinceOpen_ < 0.0f || (sinceOpen_ += dt) < 2.0f) return;
    if (!document.Path().empty() && !document.Unsaved()) {
        const auto& picture = editor_->previews.Get(document.Path());
        if (!picture.ready) return;
        if (!picture.texture) KeepPicture();
    }
    sinceOpen_ = -1.0f;
}

// ---- files

void EditorLayer::IfSaved(std::function<void()> then) {
    editor_->next = [this, then = std::move(then)] {
        editor_->document.Stop();
        if (!editor_->document.Unsaved()) {
            then();
            return;
        }
        afterQuestion_ = then;
        ask_           = true;
    };
}

bool EditorLayer::SaveTo(const fs::path& path, std::string* error) {
    if (!editor_->document.Save(path, error)) return false;
    std::string why;
    if (se::Project::Info().startScene.empty() && !se::Project::SetStartScene(ToUtf8(path), &why))
        SE_LOG_ERROR("{}", why);
    if (!editor_->debug.Changes(se::ServiceLocator::Get().GetSceneRenderer()))
        viewport_.SavePicture(ThumbnailOf(se::Project::Root()));
    KeepPicture();
    se::Logger()->info("Saved {}", ToUtf8(path));
    return true;
}

bool EditorLayer::Save() {
    if (editor_->document.Path().empty()) return SaveAs();
    std::string error;
    if (SaveTo(editor_->document.Path(), &error)) return true;
    SE_LOG_ERROR("{}", error);
    return false;
}

bool EditorLayer::SaveAs() {
    std::error_code ec;
    fs::create_directories("assets/scenes", ec);
    const auto& path   = editor_->document.Path();
    const auto  picked = PickSaveFile("Save the scene", {"Scenes", se::SceneFile::kExtension},
                                     path.empty() ? fs::path("assets/scenes") : path.parent_path(),
                                      editor_->document.Name());
    if (picked.empty()) return false;
    const fs::path inside = fs::relative(picked, fs::current_path(), ec);
    if (ec || inside.empty() || *inside.begin() == "..") {
        SE_LOG_ERROR("A scene is saved inside the project's folder: {}", ToUtf8(picked));
        return false;
    }
    std::string error;
    if (SaveTo(inside, &error)) return true;
    SE_LOG_ERROR("{}", error);
    return false;
}

void EditorLayer::Quit() {
    IfSaved([this] { animation_.IfSaved(*editor_, [] { se::Application::Get().Close(); }); });
}

void EditorLayer::Play() {
    if (editor_->document.Playing()) {
        editor_->document.Stop();
    } else {
        editor_->document.Play();
        focusViewport_ = true;
    }
}

// ---- window

void EditorLayer::Menus() {
    auto&      e        = *editor_;
    auto&      document = e.document;
    const bool editing  = !document.Playing();
    if (!ImGui::BeginMainMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New scene", "Ctrl+N")) IfSaved([&document] { document.New(); });
        if (ImGui::MenuItem("Open scene...", "Ctrl+O")) {
            e.next = [this] {
                const auto picked =
                    PickFiles("Open a scene", {"Scenes and maps", ".mstscene .mstmap"}, "assets");
                if (!picked.empty()) editor_->openScene(fs::relative(picked[0]));
            };
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S", false, editing)) e.next = [this] { Save(); };
        if (ImGui::MenuItem("Save as...", "Ctrl+Shift+S", false, editing))
            e.next = [this] { SaveAs(); };
        const std::string path = ToUtf8(document.Path());
        if (ImGui::MenuItem("Open this scene at start", nullptr,
                            !path.empty() && se::Project::Info().startScene == path,
                            !path.empty())) {
            std::string error;
            if (!se::Project::SetStartScene(path, &error)) SE_LOG_ERROR("{}", error);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Build game...", nullptr, false,
                            GameCode::Supported() && !e.build.Running() && !e.game.Compiling()))
            IfSaved([this] { askBuild_ = true; });
        ui::Tip("Makes a folder with the game, to run without the engine");
        if (ImGui::MenuItem("Open another project...")) {
            std::string error;
            if (!StartProgram(ProgramFolder() / "monster_hub.exe", {}, &error))
                SE_LOG_ERROR("Cannot start the hub: {}", error);
        }
        e.extensions.MenuEntries("File");
        ImGui::Separator();
        if (ImGui::MenuItem("Exit")) Quit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const auto selected = document.Selected();
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, document.CanUndo()))
            e.next = [&document] { document.Undo(); };
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, document.CanRedo()))
            e.next = [&document] { document.Redo(); };
        ImGui::Separator();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, selected.IsValid()))
            e.next = [&document, selected] { document.Select(document.Duplicate(selected)); };
        if (ImGui::MenuItem("Rename", "F2", false, selected.IsValid())) e.renameSelected = true;
        if (ImGui::MenuItem("Delete", "Del", false, selected.IsValid()))
            e.next = [&e, selected] { e.Delete(selected); };
        e.extensions.MenuEntries("Edit");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Create")) {
        CreateMenu(e);
        e.extensions.MenuEntries("Create");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        for (const char* name : {"Hierarchy", "Viewport", InterfacePanel::kTitle, "Inspector",
                                 "Content Browser", "Console"})
            if (ImGui::MenuItem(name)) ImGui::SetWindowFocus(name);
        if (ImGui::MenuItem(AnimationPanel::kTitle, nullptr, false, !e.graph.empty()))
            ImGui::SetWindowFocus(AnimationPanel::kTitle);
        ui::Tip("Opens with an animation graph of the Content Browser");
        e.extensions.WindowMenu();
        e.extensions.MenuEntries("View");
        ImGui::Separator();
        if (ImGui::BeginMenu("Layout")) {
            LayoutMenu();
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Tools")) {
        if (ImGui::MenuItem("Compile game code", "Ctrl+B", false,
                            GameCode::Supported() && e.game.HasSource() && !e.game.Compiling() &&
                                !e.build.Running()))
            e.Compile();
        if (ImGui::MenuItem("Compile when the code changes", nullptr, GameCode::Automatic(),
                            GameCode::Supported()))
            GameCode::SetAutomatic(!GameCode::Automatic());
        ui::Tip("When you come back to the editor after saving a source file");
        if (ImGui::MenuItem("Open the code project")) OpenCode();
        CodeEditorMenu();
        if (ImGui::MenuItem("Show the project's folder")) ShowInFolder(se::Project::Root());
        ImGui::Separator();
        if (ImGui::MenuItem("MCP server", nullptr, remote_->Running())) {
            remote_->Running() ? remote_->Stop() : remote_->Start();
            Remote::Want(remote_->Running());
        }
        ui::Tip("Lets an MCP client of yours work in this editor");
        if (ImGui::MenuItem("Copy MCP setup")) {
            ImGui::SetClipboardText(McpSetup(se::Project::Root()).c_str());
            se::Logger()->info("Copied: paste it in the MCP client's configuration");
        }
        e.extensions.MenuEntries("Tools");
        ImGui::EndMenu();
    }
    e.extensions.OtherMenus();
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Getting started", "F1")) showGuide_ = true;
        ui::Tip("English and Portuguese");
        if (ImGui::MenuItem("About")) about_ = true;
        e.extensions.MenuEntries("Help");
        ImGui::EndMenu();
    }
    const std::string title = se::Project::Info().name + "  /  " + document.Name() +
                              (document.Unsaved() ? "  (unsaved)" : "");
    const float wide = ImGui::CalcTextSize(title.c_str()).x;
    ImGui::SameLine(
        std::max(ImGui::GetCursorPosX() + ui::Em(), (ImGui::GetWindowWidth() - wide) * 0.5f));
    ImGui::TextUnformatted(title.c_str());
    const char* version = "Monster Engine " SIMPLEENGINE_VERSION_STRING;
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(version).x - ui::Em(0.8f));
    ImGui::TextDisabled("%s", version);
    ImGui::EndMainMenuBar();
}

void EditorLayer::Toolbar() {
    auto&       e        = *editor_;
    auto&       document = e.document;
    const bool  playing  = document.Playing();
    const float pad      = ui::Em(0.4f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Em(0.5f), pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    const bool open = ImGui::BeginViewportSideBar(
        "##toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, ImGui::GetFrameHeight() + pad * 2,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    if (open) {
        if (ui::IconButton("##save", ui::Icon::Save, "Save (Ctrl+S)", false, !playing))
            e.next = [this] { Save(); };
        ui::Space(0.1f);
        if (ui::IconButton("##undo", ui::Icon::Undo, "Undo (Ctrl+Z)", false, document.CanUndo()))
            e.next = [&document] { document.Undo(); };
        ui::Space(0.1f);
        if (ui::IconButton("##redo", ui::Icon::Redo, "Redo (Ctrl+Y)", false, document.CanRedo()))
            e.next = [&document] { document.Redo(); };
        ui::VerticalLine();
        const auto tool = [&](const char* id, ui::Icon icon, const char* tip, Tool which) {
            if (ui::IconButton(id, icon, tip, e.tool == which)) e.tool = which;
            ui::Space(0.1f);
        };
        tool("##select", ui::Icon::Select, "Select (Q)", Tool::Select);
        tool("##move", ui::Icon::Move, "Move (W)", Tool::Move);
        tool("##rotate", ui::Icon::Rotate, "Rotate (E)", Tool::Rotate);
        tool("##scale", ui::Icon::Scale, "Scale (R)", Tool::Scale);
        ui::VerticalLine();
        if (ui::TextButton(e.worldSpace ? "World###space" : "Local###space", ui::Icon::Globe))
            e.worldSpace = !e.worldSpace;
        ui::Tip("The axes to move and rotate along (X)");

        const float middle = ui::ButtonWidth(playing ? "Stop" : "Play", ui::Icon::Play);
        const float side   = ImGui::GetFrameHeight() * 1.15f;
        ImGui::SameLine((ImGui::GetWindowWidth() - middle) * 0.5f);
        if (ui::TextButton(playing ? "Stop###play" : "Play###play",
                           playing ? ui::Icon::Stop : ui::Icon::Play, playing))
            e.next = [this] { Play(); };
        ui::Tip(playing ? "Stop (Ctrl+P). What was changed while playing is lost"
                        : "Run the scene (Ctrl+P)");
        ui::Space(0.3f);
        if (ui::IconButton("##pause", ui::Icon::Pause, "Pause", document.Paused(), playing))
            document.SetPaused(!document.Paused());
        ui::Space(0.1f);
        if (ui::IconButton("##step", ui::Icon::Step, "One frame", false, document.Paused()))
            document.StepOnce();

        char screen[48] = "Free aspect###screen";
        if (e.screen.x > 0.0f)
            std::snprintf(screen, sizeof(screen), "%.0f x %.0f###screen", e.screen.x, e.screen.y);
        const bool  code = e.game.HasSource();
        const float right =
            (code ? ui::ButtonWidth("Compile game code", ui::Icon::Build) + ui::Em(0.4f) : 0) +
            ui::ButtonWidth(screen, ui::Icon::Gamepad) + ui::Em(0.4f) +
            ui::ButtonWidth("Layout", ui::Icon::Layout) + ui::Em(0.5f);
        ImGui::SameLine(std::max((ImGui::GetWindowWidth() + middle) * 0.5f + side * 3,
                                 ImGui::GetWindowWidth() - right));
        if (code) {
            if (ui::TextButton(
                    e.game.Compiling() ? "Compiling...###compile" : "Compile game code###compile",
                    ui::Icon::Build, false,
                    GameCode::Supported() && !e.game.Compiling() && !e.build.Running()))
                e.Compile();
            ui::Tip(GameCode::Supported() ? "Compile src/ and load it (Ctrl+B)"
                                          : "This editor was built without SE_ENGINE_SHARED");
            ui::Space(0.4f);
        }
        if (ui::TextButton(screen, ui::Icon::Gamepad)) ImGui::OpenPopup("screens");
        ui::Tip("The size of the player's screen, in the Viewport");
        if (ImGui::BeginPopup("screens")) {
            if (ScreenMenu(e.screen, true)) KeepScreen(e.screen);
            ImGui::EndPopup();
        }
        ui::Space(0.4f);
        if (ui::TextButton("Layout", ui::Icon::Layout)) ImGui::OpenPopup("layouts");
        ui::Tip("Where the panels are");
        if (ImGui::BeginPopup("layouts")) {
            LayoutMenu();
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

void EditorLayer::StatusBar() {
    const auto& document = editor_->document;
    const bool  playing  = document.Playing();
    const float pad      = ui::Em(0.15f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Em(0.8f), pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, playing ? se::theme::Hex(0x5a4420) : se::theme::Bar);
    if (ImGui::BeginViewportSideBar(
            "##status", ImGui::GetMainViewport(), ImGuiDir_Down,
            ImGui::GetTextLineHeight() + pad * 2 + ui::Em(0.3f),
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings)) {
        const auto        selected = document.Selected();
        const std::string left =
            playing ? (document.Paused() ? "Paused" : "Playing")
            : selected.IsValid()
                ? "Selected: " +
                      const_cast<se::Entity&>(selected).GetComponent<se::NameComponent>().Name
                : "Nothing selected";
        ImGui::TextUnformatted(left.c_str());
        char right[160];
        std::snprintf(right, sizeof(right), "%s     %s     %.0f FPS",
                      (editor_->build.Ended() == GameBuild::Result::Done &&
                               !editor_->build.Running()
                           ? editor_->game.Status()
                           : editor_->build.Status())
                          .c_str(),
                      se::vkgl::Active() ? "Vulkan" : "OpenGL",
                      ImGui::GetIO().Framerate);
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(right).x - ui::Em(0.8f));
        ImGui::TextUnformatted(right);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void EditorLayer::DefaultLayout(unsigned dockspace) {
    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);
    ImGuiID center = dockspace;
    ImGuiID right = 0, bottom = 0, left = 0;
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.23f, &right, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.30f, &bottom, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f, &left, &center);
    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Viewport", center);
    ImGui::DockBuilderDockWindow(InterfacePanel::kTitle, center);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Content Browser", bottom);
    ImGui::DockBuilderDockWindow("Console", bottom);
    ImGui::DockBuilderFinish(dockspace);
}

void EditorLayer::LayoutMenu() {
    if (ImGui::MenuItem("Default")) resetLayout_ = true;
    const auto saved = SavedLayouts();
    for (const fs::path& file : saved) {
        // (Read between two frames: the panels move at once.)
        if (ImGui::MenuItem(ToUtf8(file.stem()).c_str()))
            editor_->next = [file] {
                std::ifstream     in(file, std::ios::binary);
                const std::string text{std::istreambuf_iterator<char>(in), {}};
                if (!text.empty()) ImGui::LoadIniSettingsFromMemory(text.c_str(), text.size());
            };
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Save this layout...")) askLayout_ = true;
    if (ImGui::BeginMenu("Delete", !saved.empty())) {
        for (const fs::path& file : saved)
            if (ImGui::MenuItem(ToUtf8(file.stem()).c_str()) && !MoveToTrash(file))
                SE_LOG_ERROR("Cannot delete {}", ToUtf8(file));
        ImGui::EndMenu();
    }
}

void EditorLayer::Shortcuts() {
    auto&          e        = *editor_;
    auto&          document = e.document;
    const ImGuiIO& io       = ImGui::GetIO();
    if (document.Playing()) {
        // The rest of the keyboard is the game's, Esc too: many games pause with it.
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_P, false))
            e.next = [&document] { document.Stop(); };
        if (!viewport_.Focused() && !io.WantTextInput) animation_.Shortcuts(e);
        return;
    }
    if (io.WantTextInput ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return;
    if (animation_.Shortcuts(e)) return;
    const auto pressed  = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    const auto selected = document.Selected();
    e.extensions.Shortcuts();
    if (pressed(ImGuiKey_F1)) showGuide_ = !showGuide_;
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_S)) e.next = [this, as = io.KeyShift] { as ? SaveAs() : Save(); };
        if (pressed(ImGuiKey_N)) IfSaved([&document] { document.New(); });
        if (pressed(ImGuiKey_P)) e.next = [this] { Play(); };
        if (pressed(ImGuiKey_B)) e.Compile();
        if (pressed(ImGuiKey_F) && io.KeyShift && selected.IsValid()) e.moveToView = true;
        if (pressed(ImGuiKey_D) && selected.IsValid())
            e.next = [&document, selected] { document.Select(document.Duplicate(selected)); };
        if (ImGui::IsKeyPressed(ImGuiKey_Z))
            e.next = [&document, redo = io.KeyShift] { redo ? document.Redo() : document.Undo(); };
        if (ImGui::IsKeyPressed(ImGuiKey_Y)) e.next = [&document] { document.Redo(); };
        if (pressed(ImGuiKey_O)) {
            e.next = [this] {
                const auto picked =
                    PickFiles("Open a scene", {"Scenes and maps", ".mstscene .mstmap"}, "assets");
                if (!picked.empty()) editor_->openScene(fs::relative(picked[0]));
            };
        }
        return;
    }
    if (ImGui::IsMouseDown(ImGuiMouseButton_Right))
        return;  // (flying: the letters move the camera)
    if (pressed(ImGuiKey_Q)) e.tool = Tool::Select;
    if (pressed(ImGuiKey_W)) e.tool = Tool::Move;
    if (pressed(ImGuiKey_E)) e.tool = Tool::Rotate;
    if (pressed(ImGuiKey_R)) e.tool = Tool::Scale;
    if (pressed(ImGuiKey_X)) e.worldSpace = !e.worldSpace;
    if (pressed(ImGuiKey_F)) e.focusSelected = true;
    if (e.filesFocused) return;  // (the Content Browser's own F2 and Del)
    if (pressed(ImGuiKey_F2)) e.renameSelected = true;
    if (pressed(ImGuiKey_Delete) && selected.IsValid())
        e.next = [&e, selected] { e.Delete(selected); };
}

void EditorLayer::Questions() {
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    if (ask_) ImGui::OpenPopup("Unsaved changes");
    ask_ = false;
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Save the changes to '%s'?", editor_->document.Name().c_str());
        ImGui::Dummy({ui::Em(24), ui::Em(0.5f)});
        const auto end = [this](bool go) {
            if (go) editor_->next = afterQuestion_;
            afterQuestion_ = nullptr;
            ImGui::CloseCurrentPopup();
        };
        if (ui::PrimaryButton("Save", {ui::Em(7), 0})) {
            const auto then = afterQuestion_;
            end(false);
            editor_->next = [this, then] {
                if (Save()) then();
            };
        }
        ImGui::SameLine();
        if (ImGui::Button("Don't save", {ui::Em(7), 0})) end(true);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {ui::Em(7), 0})) end(false);
        ImGui::EndPopup();
    }
    if (askLayout_) ImGui::OpenPopup("Save the layout");
    askLayout_ = false;
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("Save the layout", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ui::Em(20));
        const bool enter =
            ui::InputText("##name", layoutName_, "Name", ImGuiInputTextFlags_EnterReturnsTrue);
        const bool valid =
            !layoutName_.empty() && layoutName_.find_first_of("\\/:*?\"<>|") == std::string::npos;
        if (ui::PrimaryButton("Save", {ui::Em(7), 0}, valid) || (enter && valid)) {
            std::error_code ec;
            fs::create_directories(LayoutsFolder(), ec);
            const fs::path file = LayoutsFolder() / FromUtf8(layoutName_ + ".ini");
            std::ofstream  out(file, std::ios::binary);
            out << ImGui::SaveIniSettingsToMemory();
            out.close();
            if (!out) SE_LOG_ERROR("Cannot write {}", ToUtf8(file));
            layoutName_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {ui::Em(7), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (askBuild_) {
        ImGui::OpenPopup("Build game");
        if (buildFolder_.empty())
            buildFolder_ = ToUtf8(
                GameBuild::DefaultFolder(se::Project::Root(), se::Project::Info().name));
    }
    askBuild_ = false;
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("Build game", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("A folder with the game, to run without the engine:");
        ImGui::SetNextItemWidth(ui::Em(32));
        ui::InputText("##folder", buildFolder_, "Folder");
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            const auto picked = PickFolder("Build in", se::Project::Root());
            // (Into a folder of its own: the one picked may have other things.)
            if (!picked.empty())
                buildFolder_ = ToUtf8(picked / FromUtf8(se::Project::Info().name));
        }
        ImGui::TextDisabled("An earlier build in that folder is replaced.");
        ImGui::Dummy({0, ui::Em(0.5f)});
        if (ui::PrimaryButton("Build", {ui::Em(7), 0}, !buildFolder_.empty())) {
            showBuild_ = editor_->build.Start(se::Project::Root(), FromUtf8(buildFolder_),
                                                  LogBuild);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {ui::Em(7), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (about_) ImGui::OpenPopup("About");
    about_ = false;
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("About", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Monster Engine %s", se::BuildName());
        ImGui::TextDisabled("%s", MST_CONFIG);
        ImGui::Dummy({ui::Em(16), ui::Em(0.5f)});
        if (ImGui::Button("Close", {ui::Em(7), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void EditorLayer::Guide() {
    if (!showGuide_) return;
    ImGui::SetNextWindowSize({ui::Em(72), ui::Em(46)}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver,
                            {0.5f, 0.5f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Em(), ui::Em()));
    if (ImGui::Begin((guide_.Title() + "###Guide").c_str(), &showGuide_)) guide_.Draw();
    ImGui::End();
    ImGui::PopStyleVar();
}

void EditorLayer::OnImGuiRender() {
    ImGuizmo::BeginFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigWindowsMoveFromTitleBarOnly =
        true;  // (a drag in the viewport is the camera's or the gizmo's)
    // While the game has the keyboard, the arrows and Space must not move through the panels.
    const bool gameKeys = editor_->document.Playing() && viewport_.Focused();
    io.ConfigFlags      = gameKeys ? io.ConfigFlags & ~ImGuiConfigFlags_NavEnableKeyboard
                                   : io.ConfigFlags | ImGuiConfigFlags_NavEnableKeyboard;

    Menus();
    Toolbar();
    StatusBar();
    const ImGuiID dockspace = ImGui::GetID("Editor");
    if (resetLayout_ || !ImGui::DockBuilderGetNode(dockspace)) DefaultLayout(dockspace);
    resetLayout_ = false;
    ImGui::DockSpaceOverViewport(dockspace, ImGui::GetMainViewport());

    // The inspector first: what is typed in it is finished before another panel selects something
    // else.
    inspector_.Draw(*editor_);
    hierarchy_.Draw(*editor_);
    if (std::exchange(focusViewport_, false)) ImGui::SetNextWindowFocus();
    viewport_.Draw(*editor_);
    // (Beside the viewport also in a layout saved before there was such a panel.)
    if (const auto* window = ImGui::FindWindowByName("Viewport"))
        ImGui::SetNextWindowDockID(window->DockId, ImGuiCond_FirstUseEver);
    interface_.Draw(*editor_);
    if (const auto* window = ImGui::FindWindowByName("Viewport"))
        ImGui::SetNextWindowDockID(window->DockId, ImGuiCond_FirstUseEver);
    animation_.Draw(*editor_);
    content_.Draw(*editor_);
    console_->Draw();
    editor_->extensions.DrawWindows();
    Guide();
    Questions();
    Shortcuts();
    editor_->document.EndFrame(ImGui::IsAnyItemActive() || ImGuizmo::IsUsing());
}

}  // namespace mst
