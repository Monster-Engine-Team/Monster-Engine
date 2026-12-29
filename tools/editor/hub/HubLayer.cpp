#include "HubLayer.h"

#include <Version.h>
#include <glad/glad.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <sstream>
#include <utility>

#include "EngineFolder.h"
#include "McpSetup.h"
#include "Platform.h"
#include "engine/Application.h"
#include "engine/ui/ImGuiTheme.h"
#include "ui/Widgets.h"

namespace fs    = std::filesystem;
namespace theme = se::theme;

namespace mst {
namespace {

using ui::Em;

std::string Lower(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return text;
}

// As the system writes it.
std::string Shown(fs::path path) {
    const std::u8string text = path.make_preferred().u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

std::string When(int64_t seconds) {
    if (seconds <= 0) return "Never";
    const auto day = [](std::time_t t) {
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &t);
#else
        localtime_r(&t, &local);
#endif
        return local;
    };
    const std::tm then = day(seconds), now = day(std::time(nullptr));
    // Whole days between the two dates, whatever the hour.
    using namespace std::chrono;
    const auto date = [](const std::tm& t) {
        return sys_days(year(t.tm_year + 1900) / (t.tm_mon + 1) / t.tm_mday);
    };
    const auto days = (date(now) - date(then)).count();
    char       text[32];
    std::strftime(text, sizeof(text), "%H:%M", &then);
    if (days <= 0) return std::string("Today, ") + text;
    if (days == 1) return "Yesterday";
    if (days < 7) return std::to_string(days) + " days ago";
    if (days < 14) return "A week ago";
    if (days < 31) return std::to_string(days / 7) + " weeks ago";
    std::strftime(text, sizeof(text), "%Y-%m-%d", &then);
    return text;
}

std::shared_ptr<se::Texture> Picture(const fs::path& file) {
    std::error_code ec;
    if (!fs::exists(file, ec)) return nullptr;
    auto picture = std::make_shared<se::Texture>(file.string());
    return picture->IsValid() ? picture : nullptr;
}

// A picture, or an icon in its place.
void DrawPicture(const std::shared_ptr<se::Texture>& picture, ImVec2 at, ImVec2 size) {
    auto*        list = ImGui::GetWindowDrawList();
    const ImVec2 end(at.x + size.x, at.y + size.y);
    if (picture) {
        list->AddImageRounded(static_cast<ImTextureID>(picture->GetId()), at, end, {0, 1}, {1, 0},
                              IM_COL32_WHITE, Em(0.2f));  // (textures are kept bottom row first)
        return;
    }
    list->AddRectFilled(at, end, ImGui::GetColorU32(theme::Header), Em(0.2f));
    ui::DrawIcon(list, ui::Icon::Cube, {at.x + size.x * 0.5f, at.y + size.y * 0.5f}, Em(2.0f),
                 ImGui::GetColorU32(theme::TextMuted));
}

void Text(const char* text, float size, const ImVec4& color) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * size);
    ImGui::TextColored(color, "%s", text);
    ImGui::PopFont();
}

constexpr ImVec4 kWhite{1, 1, 1, 1};

}  // namespace

void HubLayer::OnAttach() {
    logo_      = Picture(se::EngineRoot() / "logo.png");
    templates_ = LoadTemplates();
    if (templates_.empty()) {
        message_ = "No project templates were found beside the hub. Build monster_hub again.";
        failed_  = true;
    }
    for (const auto& one : templates_) previews_.push_back(Picture(one.Preview()));
    Reload();
    location_ =
        Shown(list_.location.empty() ? DocumentsFolder() / "Monster Projects" : list_.location);
    guide_.actions["mcp"]  = [] { return McpSetup(); };
    guide_.actions["docs"] = [] {
        ShowInFolder(EngineFolder() / "docs" / "Wiki.md");
        return std::string();
    };
    if (!Installed()) return;
    if (const std::string version = UnfinishedUpdate(); !version.empty()) {
        message_ =
            "Monster Engine " + version + " was not installed. What happened is in " + UpdateLog();
        failed_ = true;
    }
    if (ChecksForUpdates()) updater_.Check();
}

void HubLayer::Reload() {
    list_ = ProjectList::Load();
    rows_.clear();
    for (const auto& known : list_.projects) {
        Row             row{known, {}, Shown(known.folder), When(known.opened), {}, {}};
        std::error_code ec;
        if (!fs::is_directory(known.folder, ec)) {
            row.problem = "Folder not found: " + row.folder;
        } else if (se::Project::Read(known.folder, row.info, &row.problem)) {
            row.picture = Picture(ThumbnailOf(known.folder));
        }
        if (row.info.name.empty()) row.info.name = ToUtf8(known.folder.filename());
        rows_.push_back(std::move(row));
    }
}

void HubLayer::OnUpdate(float) {
    if (auto next = std::exchange(next_, nullptr)) next();
    // An editor may have written the list or a picture meanwhile: read again when the user is back.
    static bool focused = true;
    const bool  now     = glfwGetWindowAttrib(se::Application::Get().GetWindow().GetNativeWindow(),
                                              GLFW_FOCUSED) != 0;
    if (now && !focused && !new_) Reload();
    focused = now;
    KeepUpdating();
}

void HubLayer::OnRender() {
    glClearColor(theme::Background.x, theme::Background.y, theme::Background.z, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

// ---- actions

void HubLayer::Open(const fs::path& folder) {
    list_ = ProjectList::Load();
    list_.Opened(folder);
    list_.Save();
    Reload();
    std::string error;
    failed_ = !StartProgram(ProgramFolder() / "monster_editor.exe", {"--project", ToUtf8(folder)},
                            &error);
    if (failed_) {
        message_ = "Cannot start the editor: " + error;
    } else {
        message_ = "Opening " + ToUtf8(folder.filename()) + "...";
        until_   = ImGui::GetTime() + 6;
    }
}

void HubLayer::OpenFolder() {
    const fs::path folder = PickFolder("Open a project's folder", FromUtf8(location_));
    if (folder.empty()) return;
    se::ProjectInfo info;
    std::string     error;
    if (!se::Project::Read(folder, info, &error)) {
        message_ = "Not a project: " + error;
        failed_  = true;
        return;
    }
    Open(folder);
}

void HubLayer::Locate(const fs::path& lost) {
    const fs::path folder =
        PickFolder("Where is " + ToUtf8(lost.filename()) + "?", FromUtf8(location_));
    if (folder.empty()) return;
    se::ProjectInfo info;
    std::string     error;
    if (!se::Project::Read(folder, info, &error)) {
        message_ = "Not a project: " + error;
        failed_  = true;
        return;
    }
    list_          = ProjectList::Load();
    int64_t opened = 0;
    for (const auto& one : list_.projects)
        if (one.folder == lost) opened = one.opened;
    list_.Remove(lost), list_.Remove(folder);
    list_.projects.push_back({folder, opened});
    list_.Save();
    message_.clear();
    Reload();
}

void HubLayer::Create() {
    fs::path    made;
    std::string error;
    if (!CreateProject(templates_[template_], name_, FromUtf8(location_), made, &error)) {
        message_ = error;
        failed_  = true;
        return;
    }
    new_           = false;
    list_          = ProjectList::Load();
    list_.location = FromUtf8(location_);
    list_.Save();
    Open(made);
}

void HubLayer::KeepUpdating() {
    updater_.Poll();
    if (asked_ && updater_.step != Updater::Step::Checking) {
        asked_   = false;
        failed_  = updater_.step == Updater::Step::Failed;
        message_ = failed_          ? updater_.problem
                   : updater_.found ? ""
                                    : "There is no newer Monster Engine.";
        until_   = ImGui::GetTime() + 6;
    }
    // Not from under a page that is being filled in.
    if (updater_.step != Updater::Step::Ready || new_ || showGuide_ || ImGui::GetTime() < look_)
        return;
    look_    = ImGui::GetTime() + 0.5;
    editors_ = OpenEditors();
    if (editors_.empty() && updater_.Install()) se::Application::Get().Close();
}

// ---- window

void HubLayer::OnImGuiRender() {
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Em(1.1f), Em(0.6f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::Background);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::Panel);
    ImGui::Begin("Hub", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    Header();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(2.2f), Em(1.8f)));
    ImGui::BeginChild("Page", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    if (showGuide_) {
        guide_.Draw();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) showGuide_ = false;
    } else {
        new_ ? NewProject() : Projects();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(5);
}

void HubLayer::Header() {
    const float  high = Em(5.6f), wide = ImGui::GetWindowWidth(), pad = Em(2.2f), mark = Em(2.8f);
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    auto*        list = ImGui::GetWindowDrawList();
    list->AddRectFilled(at, {at.x + wide, at.y + high}, ImGui::GetColorU32(theme::Panel));
    list->AddLine({at.x, at.y + high}, {at.x + wide, at.y + high},
                  ImGui::GetColorU32(theme::Border));
    const ImVec2 logo(at.x + pad, at.y + (high - mark) * 0.5f);
    DrawPicture(logo_, logo, {mark, mark});

    ImGui::SetCursorScreenPos({logo.x + mark + Em(0.9f), at.y + Em(1.35f)});
    ImGui::BeginGroup();
    Text("Monster Hub", 1.3f, kWhite);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - Em(0.2f));
    ImGui::TextDisabled("Engine v" SIMPLEENGINE_VERSION_STRING);
    ImGui::EndGroup();

    if (showGuide_) {
        const float back = ui::ButtonWidth("Back to projects");
        ImGui::SetCursorScreenPos(
            {at.x + wide - pad - back, at.y + (high - ImGui::GetFrameHeight()) * 0.5f});
        if (ImGui::Button("Back to projects")) showGuide_ = false;
    } else if (!new_) {
        const float more    = Installed() ? ImGui::GetFrameHeight() * 1.15f + Em(0.8f) : 0,
                    primary = ui::ButtonWidth("New project") + more,
                    other   = ui::ButtonWidth("Open folder"),
                    guide   = ui::ButtonWidth(guide_.Title().c_str());
        ImGui::SetCursorScreenPos({at.x + wide - pad - primary - other - guide - Em(1.6f),
                                   at.y + (high - ImGui::GetFrameHeight()) * 0.5f});
        if (ImGui::Button((guide_.Title() + "###guide").c_str())) showGuide_ = true;
        ImGui::SameLine(0, Em(0.8f));
        if (ImGui::Button("Open folder")) next_ = [this] { OpenFolder(); };
        ImGui::SameLine(0, Em(0.8f));
        if (ui::PrimaryButton("New project", {0, 0}, !templates_.empty()))
            new_ = true, message_.clear();
        if (more > 0) {
            ImGui::SameLine(0, Em(0.8f));
            UpdateMenu();
        }
    }
    ImGui::SetCursorScreenPos({at.x, at.y + high + 1});
}

void HubLayer::Projects() {
    Text("Projects", 1.7f, kWhite);
    const float search = Em(18.5f);
    ImGui::SameLine(ImGui::GetWindowWidth() - Em(2.2f) - search);
    ui::SearchBox("##search", search_, "Search by name or folder", search);
    if (!failed_ && ImGui::GetTime() > until_) message_.clear();
    if (!message_.empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(failed_ ? theme::Error : theme::TextMuted, "%s", message_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy({0, Em(0.3f)});
    if (updater_.found && !later_) UpdateNotice();

    if (rows_.empty()) {
        ImGui::Dummy({0, Em(5)});
        const auto center = [](const char* text) {
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(text).x) * 0.5f);
        };
        center("No projects yet");
        ImGui::TextUnformatted("No projects yet");
        center("Make a new one, or open the folder of one you have.");
        ImGui::TextDisabled("Make a new one, or open the folder of one you have.");
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(Em(0.8f), Em(0.75f)));
    if (ImGui::BeginTable("Projects", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableSetupColumn("Engine", ImGuiTableColumnFlags_WidthStretch, 0.16f);
        ImGui::TableSetupColumn("Last opened", ImGuiTableColumnFlags_WidthStretch, 0.17f);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, Em(9.5f));
        ImGui::TableNextRow();
        for (const char* title : {"Name", "Engine", "Last opened"})
            ImGui::TableNextColumn(), ImGui::TextDisabled("%s", title);
        const std::string wanted = Lower(search_);
        for (size_t i = 0; i < rows_.size(); ++i)
            if (wanted.empty() ||
                Lower(rows_[i].info.name + " " + rows_[i].folder).find(wanted) != std::string::npos)
                ProjectRow(i);
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
}

void HubLayer::UpdateMenu() {
    if (ui::IconButton("updates", ui::Icon::More, "Updates")) ImGui::OpenPopup("updates menu");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(0.5f), Em(0.5f)));
    if (ImGui::BeginPopup("updates menu")) {
        const bool on = ChecksForUpdates();
        if (ImGui::MenuItem("Look for updates at start", nullptr, on)) SetChecksForUpdates(!on);
        const bool busy =
            updater_.step != Updater::Step::Idle && updater_.step != Updater::Step::Failed;
        if (ImGui::MenuItem("Look for updates now", nullptr, false, !busy)) {
            updater_.Check();
            asked_ = true, later_ = false;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void HubLayer::UpdateNotice() {
    using Step             = Updater::Step;
    const Release& release = *updater_.found;
    const Step     step    = updater_.step;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(1.1f), Em(0.9f)));
    ImGui::BeginChild("Update", {0, 0},
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
    const ImVec2 at   = ImGui::GetCursorPos();
    const float  wide = ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();
    Text(("Monster Engine " + release.version + " is available").c_str(), 1.15f, kWhite);
    ImGui::TextDisabled("You have %s. %.0f MB to download.", SIMPLEENGINE_VERSION_STRING,
                        static_cast<double>(release.size) / 1e6);
    ImGui::EndGroup();
    const ImVec2 below = ImGui::GetCursorPos();

    if (step == Step::Downloading || step == Step::Ready) {
        ImGui::SetCursorPos({at.x + wide - ui::ButtonWidth("Cancel"), at.y});
        if (ImGui::Button("Cancel")) next_ = [this] { updater_.Cancel(); };
    } else {
        const char* label = step == Step::Failed ? "Try again" : "Update";
        ImGui::SetCursorPos(
            {at.x + wide - ui::ButtonWidth("Later") - ui::ButtonWidth(label) - Em(0.6f), at.y});
        if (ImGui::Button("Later")) next_ = [this] { later_ = true; };
        ImGui::SetItemTooltip("Until the hub is opened again");
        ImGui::SameLine(0, Em(0.6f));
        if (ui::PrimaryButton(label, {0, 0}, step != Step::Checking))
            next_ = [this] { updater_.Download(); };
        ImGui::SetItemTooltip(
            "Closes the hub and the MCP servers, installs, and opens the hub again");
    }

    ImGui::SetCursorPos({below.x, below.y + Em(0.3f)});
    ImGui::PushTextWrapPos();
    if (step == Step::Downloading) {
        ImGui::ProgressBar(updater_.Progress(), {-1, Em(1.3f)});
    } else if (step == Step::Ready) {
        for (const auto& editor : editors_) ImGui::BulletText("%s", editor.c_str());
        ImGui::TextColored(theme::Warning, "%s",
                           editors_.empty() ? "Starting the installer..."
                                            : "Save your work and close the editor: the update "
                                              "starts after that.");
    } else if (step == Step::Failed) {
        ImGui::TextColored(theme::Error, "%s", updater_.problem.c_str());
    } else if (!release.notes.empty()) {
        ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, Em(11)});
        ImGui::BeginChild("Notes", {0, 0}, ImGuiChildFlags_AutoResizeY);
        ImGui::PushTextWrapPos();
        // The headings and lists of its Markdown; the rest as it is written.
        std::istringstream lines(release.notes);
        for (std::string line; std::getline(lines, line);) {
            for (const char* mark : {"**", "`"})
                for (size_t i; (i = line.find(mark)) != std::string::npos;)
                    line.erase(i, std::char_traits<char>::length(mark));
            const size_t text = line.find_first_not_of("# ");
            if (line.empty())
                ImGui::Dummy({0, 0});
            else if (line.starts_with('#') && text != std::string::npos)
                ImGui::TextColored(kWhite, "%s", line.c_str() + text);
            else if (line.starts_with("- ") || line.starts_with("* "))
                ImGui::Bullet(), ImGui::TextUnformatted(line.c_str() + 2);
            else
                ImGui::TextUnformatted(line.c_str());
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::Dummy({0, Em(0.3f)});
}

void HubLayer::ProjectRow(size_t index) {
    const Row&   row  = rows_[index];
    const bool   lost = !row.problem.empty();
    const ImVec2 picture(Em(9.1f), Em(9.1f) * 9 / 16);
    ImGui::PushID(row.folder.c_str());
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    // The whole row answers to the mouse, below its buttons.
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme::Panel);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, theme::Panel);
    ImGui::Selectable("##row", false,
                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                          ImGuiSelectableFlags_AllowDoubleClick,
                      {0, picture.y});
    ImGui::PopStyleColor(2);
    if (!lost && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
        next_ = [this, folder = row.known.folder] { Open(folder); };
    DrawPicture(row.picture, at, picture);
    ImGui::SetCursorScreenPos({at.x + picture.x + Em(1.1f), at.y + (picture.y - Em(2.6f)) * 0.5f});
    ImGui::BeginGroup();
    Text(row.info.name.c_str(), 1.15f, lost ? theme::TextMuted : kWhite);
    ImGui::TextColored(lost ? theme::Error : theme::TextMuted, "%s",
                       lost ? row.problem.c_str() : row.folder.c_str());
    ImGui::EndGroup();
    if (ImGui::CalcTextSize(row.folder.c_str()).x > ImGui::GetContentRegionAvail().x - picture.x)
        ImGui::SetItemTooltip("%s", row.folder.c_str());

    const float line = at.y + (picture.y - ImGui::GetTextLineHeight()) * 0.5f;
    ImGui::TableNextColumn();
    const bool older = !lost && OlderVersion(row.info.engineVersion, SIMPLEENGINE_VERSION_STRING),
               newer = !lost && OlderVersion(SIMPLEENGINE_VERSION_STRING, row.info.engineVersion);
    ImGui::SetCursorScreenPos(
        {ImGui::GetCursorScreenPos().x, line - (older || newer ? Em(0.65f) : 0)});
    ImGui::BeginGroup();
    if (!row.info.engineVersion.empty())
        ImGui::TextUnformatted(("v" + row.info.engineVersion).c_str());
    if (older) ImGui::TextColored(theme::Warning, "Will be upgraded");
    if (newer) ImGui::TextColored(theme::Warning, "Made by a newer engine");
    ImGui::EndGroup();
    ImGui::TableNextColumn();
    ImGui::SetCursorScreenPos({ImGui::GetCursorScreenPos().x, line});
    ImGui::TextUnformatted(row.opened.c_str());

    ImGui::TableNextColumn();
    ImGui::SetCursorScreenPos(
        {ImGui::GetCursorScreenPos().x, at.y + (picture.y - ImGui::GetFrameHeight()) * 0.5f});
    if (ImGui::Button(lost ? "Locate" : "Open", {Em(5.6f), 0}))
        next_ = [this, lost, folder = row.known.folder] { lost ? Locate(folder) : Open(folder); };
    ImGui::SameLine(0, Em(0.4f));
    if (ui::IconButton("more", ui::Icon::More, "More actions")) ImGui::OpenPopup("actions");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(0.5f), Em(0.5f)));
    if (ImGui::BeginPopup("actions")) {
        if (ImGui::MenuItem("Show in folder", nullptr, false, !lost))
            ShowInFolder(row.known.folder);
        if (ImGui::MenuItem("Remove from the list"))
            next_ = [this, folder = row.known.folder] {
                list_ = ProjectList::Load();
                list_.Remove(folder);
                list_.Save();
                Reload();
            };
        ImGui::SetItemTooltip("The project's files stay where they are");
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
}

void HubLayer::NewProject() {
    Text("New project", 1.7f, kWhite);
    ImGui::Dummy({0, Em(0.5f)});
    const float gap = Em(2.8f), whole = ImGui::GetContentRegionAvail().x,
                left = (whole - gap) * 0.5f;
    const ImVec2 top = ImGui::GetCursorPos();

    ImGui::BeginChild("Templates", {left, 0});
    ImGui::TextDisabled("Template");
    for (size_t i = 0; i < templates_.size(); ++i) TemplateCard(i);
    ImGui::EndChild();

    ImGui::SetCursorPos({top.x + left + gap, top.y});
    ImGui::BeginChild("Settings", {0, 0});
    const float       wide  = ImGui::GetContentRegionAvail().x;
    const std::string wrong = WrongName(name_);
    ImGui::TextDisabled("Name");
    ImGui::SetNextItemWidth(wide);
    ImGui::PushStyleColor(ImGuiCol_Border, wrong.empty() ? theme::BorderHigh : theme::Error);
    ui::InputText("##name", name_);
    ImGui::PopStyleColor();
    ImGui::Dummy({0, Em(0.3f)});
    ImGui::TextDisabled("Location");
    const float browse = ui::ButtonWidth("Browse");
    ImGui::SetNextItemWidth(wide - browse - Em(0.5f));
    ui::InputText("##location", location_);
    ImGui::SameLine(0, Em(0.5f));
    if (ImGui::Button("Browse"))
        next_ = [this] {
            const fs::path folder = PickFolder("Where to make the project", FromUtf8(location_));
            if (!folder.empty()) location_ = Shown(folder);
        };
    ImGui::Dummy({0, Em(0.3f)});
    Created();

    const float       bottom  = ImGui::GetWindowHeight() - ImGui::GetFrameHeight();
    const std::string problem = !wrong.empty()      ? wrong
                                : location_.empty() ? "Choose a location."
                                : failed_           ? message_
                                                    : "";
    if (!problem.empty()) {
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY() + Em(0.3f), bottom - Em(3.2f)));
        ImGui::PushTextWrapPos();
        ImGui::TextColored(theme::Error, "%s", problem.c_str());
        ImGui::PopTextWrapPos();
    }
    const float create = ui::ButtonWidth("Create and open"), cancel = ui::ButtonWidth("Cancel");
    ImGui::SetCursorPos(
        {wide - create - cancel - Em(0.6f), std::max(ImGui::GetCursorPosY() + Em(0.5f), bottom)});
    if (ImGui::Button("Cancel") ||
        (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive()))
        new_ = false, failed_ = false, message_.clear();
    ImGui::SameLine(0, Em(0.6f));
    if (ui::PrimaryButton("Create and open", {0, 0}, wrong.empty() && !location_.empty()))
        next_ = [this] { Create(); };
    ImGui::EndChild();
}

void HubLayer::TemplateCard(size_t index) {
    const Template& one = templates_[index];
    const ImVec2    picture(Em(11.4f), Em(11.4f) * 9 / 16);
    const float     pad = Em(0.75f);
    const ImVec2    size(ImGui::GetContentRegionAvail().x, picture.y + pad * 2),
        at = ImGui::GetCursorScreenPos();
    ImGui::PushID(one.name.c_str());
    if (ImGui::InvisibleButton("card", size)) template_ = index;
    const bool chosen = template_ == index, over = ImGui::IsItemHovered();
    auto*      list = ImGui::GetWindowDrawList();
    list->AddRectFilled(at, {at.x + size.x, at.y + size.y},
                        ImGui::GetColorU32(over ? theme::Header : theme::Panel), Em(0.3f));
    if (chosen)
        list->AddRect({at.x + 1, at.y + 1}, {at.x + size.x - 1, at.y + size.y - 1},
                      ImGui::GetColorU32(theme::Accent), Em(0.3f), 0, 2);
    DrawPicture(previews_[index], {at.x + pad, at.y + pad}, picture);
    const ImVec2 after = ImGui::GetCursorScreenPos();
    const float  x     = at.x + pad + picture.x + Em(1.1f);
    ImGui::SetCursorScreenPos({x, at.y + (size.y - Em(2.9f)) * 0.5f});
    ImGui::BeginGroup();
    Text(one.name.c_str(), 1.15f, kWhite);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + at.x + size.x - pad - x);
    ImGui::TextDisabled("%s", one.about.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::SetCursorScreenPos(after);
    ImGui::Dummy({0, 0});
    ImGui::PopID();
}

void HubLayer::Created() {
    const std::string name = WrongName(name_).empty() ? name_ : "name";
    ImGui::TextDisabled("What gets created");
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(1), Em(0.8f)));
    ImGui::BeginChild("Files", {0, 0},
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
    ImGui::TextWrapped("%s", Shown(FromUtf8(location_) / name).c_str());
    for (const auto& [file, what] :
         {std::pair<std::string, const char*>{name + ".mstproj", "project file"},
          {"assets/", "scenes, models, materials"},
          {"src/", "game code (DLL)"},
          {"CMakeLists.txt", "build"}}) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Em(1.2f));
        ImGui::TextUnformatted(file.c_str());
        ImGui::SameLine(Em(13));
        ImGui::TextDisabled("%s", what);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

}  // namespace mst
