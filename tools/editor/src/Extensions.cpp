#include "Extensions.h"

#include <imgui_internal.h>

#include <fstream>
#include <set>

#include "Editor.h"
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

// The menus of the editor's bar, in EditorLayer::Menus.
const std::set<std::string> kMenus = {"File", "Edit", "Create", "View", "Tools", "Help"};

fs::path OpenWindowsFile() {
    return se::Project::SavedDir() / "windows.txt";
}

// "Ctrl+Shift+K"; 0 when it cannot be read.
ImGuiKeyChord Chord(const std::string& text) {
    ImGuiKeyChord chord = 0;
    bool          key   = false;
    for (size_t at = 0; at <= text.size();) {
        const size_t      end  = std::min(text.find('+', at), text.size());
        const std::string part = text.substr(at, end - at);
        at                     = end + 1;
        if (part == "Ctrl") {
            chord |= ImGuiMod_Ctrl;
        } else if (part == "Shift") {
            chord |= ImGuiMod_Shift;
        } else if (part == "Alt") {
            chord |= ImGuiMod_Alt;
        } else {
            for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
                if (part == ImGui::GetKeyName(static_cast<ImGuiKey>(k))) chord |= k, key = true;
        }
    }
    return key ? chord : 0;
}

}  // namespace

std::string Extensions::Guarded(const std::function<void()>& code) {
    ImGuiIO&                io = ImGui::GetIO();
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    const bool  assert_ = std::exchange(io.ConfigErrorRecoveryEnableAssert, false);
    const bool  tip     = io.ConfigErrorRecoveryEnableTooltip;
    std::string error;
    try {
        code();
    } catch (const std::exception& e) {
        error = e.what();
        if (error.empty()) error = "exception";
    } catch (...) { error = "unknown exception"; }
    // Ends what was begun and left open. After an exception that is no mistake to point out.
    if (!error.empty()) io.ConfigErrorRecoveryEnableTooltip = false;
    ImGui::ErrorRecoveryTryToRecoverState(&state);
    io.ConfigErrorRecoveryEnableAssert  = assert_;
    io.ConfigErrorRecoveryEnableTooltip = tip;
    return error;
}

bool Extensions::Failed(const std::string& error) {
    ImGui::PushStyleColor(ImGuiCol_Text, se::theme::Error);
    ImGui::TextWrapped("The project's code failed: %s", error.c_str());
    ImGui::PopStyleColor();
    return ImGui::Button("Try again");
}

void Extensions::Load(const se::GameModule& module) {
    const auto enter =
        reinterpret_cast<void (*)(se::EditorExtensions&)>(module.Find("SE_GameEditor"));
    if (!enter) return;
    try {
        enter(all_);
    } catch (const std::exception& e) { SE_LOG_ERROR("SE_GAME_EDITOR: {}", e.what()); }
    for (const auto& entry : all_.menus)
        if (!entry.shortcut.empty() && !Chord(entry.shortcut))
            SE_LOG_WARN("Menu '{}': unknown shortcut '{}'", entry.path, entry.shortcut);
    std::ifstream in(OpenWindowsFile());
    for (std::string title; std::getline(in, title);)
        for (const auto& type : all_.windows)
            if (type.title == title) open_[title];
}

void Extensions::Unload() {
    open_.clear(), inspectErrors_.clear();
    all_ = {};
}

void Extensions::Remember() const {
    std::error_code ec;
    fs::create_directories(OpenWindowsFile().parent_path(), ec);
    std::ofstream out(OpenWindowsFile());
    for (const auto& [title, open] : open_) out << title << "\n";
}

void Extensions::OpenWindow(const std::string& title) {
    for (const auto& type : all_.windows) {
        if (type.title != title) continue;
        open_[title].front = true;
        Remember();
        return;
    }
    SE_LOG_WARN("The project has no window '{}'", title);
}

void Extensions::DrawWindows() {
    std::vector<std::string> closed;
    // (By a copy of the titles: a window may open another.)
    std::vector<std::string> titles;
    for (const auto& [title, open] : open_) titles.push_back(title);
    for (const auto& title : titles) {
        auto&      open  = open_[title];
        const auto fresh = std::find_if(all_.windows.begin(), all_.windows.end(),
                                        [&](const auto& type) { return type.title == title; });
        if (!open.window && open.error.empty()) {
            open.error = Guarded([&] { open.window = fresh->make(); });
            if (!open.error.empty()) SE_LOG_ERROR("Window '{}': {}", title, open.error);
        }
        const ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::SetNextWindowSize({ui::Em(26), ui::Em(24)}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(main->GetCenter(), ImGuiCond_FirstUseEver, {0.5f, 0.5f});
        if (std::exchange(open.front, false)) ImGui::SetNextWindowFocus();
        bool stay = true;
        // (Its own name for ImGui: one called "Console" is not the editor's.)
        if (ImGui::Begin((title + "###project/" + title).c_str(), &stay)) {
            if (!open.error.empty()) {
                if (Failed(open.error)) open.error.clear(), open.window.reset();
            } else {
                open.error = Guarded([&] { open.window->OnGUI(*this); });
                if (!open.error.empty()) SE_LOG_ERROR("Window '{}': {}", title, open.error);
            }
        }
        ImGui::End();
        if (!stay) closed.push_back(title);
    }
    for (const auto& title : closed) open_.erase(title);
    if (!closed.empty()) Remember();
}

void Extensions::WindowMenu() {
    if (all_.windows.empty()) return;
    ImGui::Separator();
    for (const auto& type : all_.windows)
        if (ImGui::MenuItem(type.title.c_str(), nullptr, open_.contains(type.title)))
            OpenWindow(type.title);
}

bool Extensions::Enabled(const se::EditorExtensions::MenuEntry& entry) const {
    try {
        return !entry.enabled || entry.enabled(*this);
    } catch (...) { return false; }
}

bool Extensions::RunMenu(const std::string& path) {
    for (const auto& entry : all_.menus) {
        if (entry.path != path || !Enabled(entry)) continue;
        Later([this, action = entry.action, path] {
            try {
                action(*this);
            } catch (const std::exception& e) {
                SE_LOG_ERROR("Menu '{}': {}", path, e.what());
            } catch (...) { SE_LOG_ERROR("Menu '{}': unknown exception", path); }
        });
        return true;
    }
    return false;
}

void Extensions::Submenu(const std::string& prefix) {
    std::set<std::string> drawn;
    for (const auto& entry : all_.menus) {
        if (!entry.path.starts_with(prefix)) continue;
        const std::string rest  = entry.path.substr(prefix.size());
        const size_t      slash = rest.find('/');
        if (slash == std::string::npos) {
            if (ImGui::MenuItem(rest.c_str(), entry.shortcut.c_str(), false, Enabled(entry)))
                RunMenu(entry.path);
        } else if (const std::string name = rest.substr(0, slash); drawn.insert(name).second) {
            if (ImGui::BeginMenu(name.c_str())) {
                Submenu(prefix + name + "/");
                ImGui::EndMenu();
            }
        }
    }
}

void Extensions::MenuEntries(const std::string& menu) {
    const std::string prefix = menu + "/";
    if (std::none_of(all_.menus.begin(), all_.menus.end(),
                     [&](const auto& entry) { return entry.path.starts_with(prefix); }))
        return;
    ImGui::Separator();
    Submenu(prefix);
}

void Extensions::OtherMenus() {
    std::set<std::string> drawn = kMenus;
    for (const auto& entry : all_.menus) {
        const size_t      slash = entry.path.find('/');
        const std::string name  = entry.path.substr(0, slash);
        if (slash == std::string::npos || !drawn.insert(name).second) continue;
        if (ImGui::BeginMenu(name.c_str())) {
            Submenu(name + "/");
            ImGui::EndMenu();
        }
    }
}

void Extensions::Shortcuts() {
    for (const auto& entry : all_.menus) {
        const ImGuiKeyChord chord = Chord(entry.shortcut);
        if (chord && ImGui::IsKeyChordPressed(chord)) RunMenu(entry.path);
    }
}

bool Extensions::Inspect(se::Entity entity, const se::ComponentType& type, void* component,
                         const std::function<bool(const std::string&)>& fields) {
    for (const auto& inspector : all_.inspectors) {
        if (inspector.component != type.name) continue;
        std::string& error = inspectErrors_[type.name];
        if (!error.empty()) {
            if (Failed(error)) error.clear();
            return true;
        }
        fields_ = &fields, changed_ = false;
        error   = Guarded([&] { inspector.draw(*this, component); });
        fields_ = nullptr;
        if (!error.empty()) SE_LOG_ERROR("Inspector of '{}': {}", type.name, error);
        if (std::exchange(changed_, false)) {
            if (type.changed) type.changed(entity, component);
            editor_.document.Touch();
        }
        return true;
    }
    return false;
}

se::Scene& Extensions::GetScene() {
    return editor_.document.Scene();
}
bool Extensions::Playing() const {
    return editor_.document.Playing();
}
se::Entity Extensions::Selected() const {
    return editor_.document.Selected();
}
void Extensions::Select(se::Entity entity) {
    editor_.document.Select(entity);
}
void Extensions::Changed() {
    changed_ = true;
    editor_.document.Touch();
}
void Extensions::Changed(se::Entity entity) {
    if (entity.IsValid())
        for (const auto& type : se::ComponentRegistry::Get().All())
            if (void* component = type->changed ? type->get(entity) : nullptr)
                type->changed(entity, component);
    editor_.document.Touch();
}
void Extensions::Later(std::function<void()> action) {
    editor_.next = [before = std::move(editor_.next), action = std::move(action)] {
        if (before) before();
        action();
    };
}
void Extensions::DrawFields() {
    if (fields_ && (*fields_)("")) Changed();
}
void Extensions::DrawField(const std::string& name) {
    if (fields_ && (*fields_)(name)) Changed();
}

}  // namespace mst
