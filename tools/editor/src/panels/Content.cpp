#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

#include "../CodeEditor.h"
#include "Panels.h"
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct Look {
    ui::Icon    icon;
    ImVec4      color;
    const char* kind;
};

Look LookOf(const fs::path& path, bool folder) {
    if (folder) return {ui::Icon::Folder, se::theme::Accent, "Folder"};
    const std::string e  = Lower(ToUtf8(path.extension()));
    const auto        is = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* x) { return e == x; });
    };
    if (is({".mstscene"})) return {ui::Icon::Scene, se::theme::Accent, "Scene"};
    if (is({".mstmap"})) return {ui::Icon::Scene, se::theme::TextMuted, "Map"};
    if (is({".fbx", ".gltf", ".glb", ".obj"})) return {ui::Icon::Model, se::theme::AxisZ, "Model"};
    if (is({".mstmat"})) return {ui::Icon::Material, se::theme::AxisY, "Material"};
    if (is({".png", ".jpg", ".jpeg", ".tga", ".hdr", ".exr", ".bmp", ".ktx", ".dds"}))
        return {ui::Icon::Image, se::theme::Hex(0xc792ea), "Image"};
    if (is({".wav", ".ogg", ".mp3", ".flac"}))
        return {ui::Icon::Sound, se::theme::Hex(0x5fd0c5), "Sound"};
    if (is({".cpp", ".h", ".hpp", ".vert", ".frag", ".comp", ".glsl", ".json", ".cfg", ".rml",
            ".rcss"}))
        return {ui::Icon::Code, se::theme::TextMuted, "Text"};
    return {ui::Icon::File, se::theme::TextMuted, "File"};
}

bool ByKindThenName(bool aFolder, const std::string& a, bool bFolder, const std::string& b) {
    return aFolder != bFolder ? aFolder : Lower(a) < Lower(b);
}

// A name that is free in the folder: "Name", "Name 1", ...
fs::path FreePath(const fs::path& folder, const fs::path& stem, const fs::path& extension) {
    std::error_code ec;
    fs::path        path = folder / stem;
    path += extension;
    for (int i = 1; fs::exists(path, ec); ++i) {
        path = folder / stem;
        path += " " + std::to_string(i);
        path += extension;
    }
    return path;
}

}  // namespace

void ContentPanel::Go(const fs::path& folder) {
    folder_ = folder;
    reveal_ = true;
    selected_.clear();
    readAt_ = {};
}

void ContentPanel::Read() {
    // Once a second is enough to follow what other programs do to the folder.
    const auto now = std::chrono::steady_clock::now();
    if (readAt_.time_since_epoch().count() != 0 && now - readAt_ < std::chrono::seconds(1)) return;
    readAt_ = now;
    std::error_code ec;
    if (!fs::is_directory(folder_, ec)) folder_ = "assets";
    items_.clear();
    const auto add = [&](const fs::directory_entry& entry) {
        items_.push_back({entry.path(), ToUtf8(entry.path().filename()), entry.is_directory(ec)});
    };
    if (search_.empty()) {
        for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec))
            add(*it);
    } else {
        // (A search goes through the folders below too.)
        const std::string part = Lower(search_);
        for (fs::recursive_directory_iterator
                 it(folder_, fs::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end && items_.size() < 500; it.increment(ec))
            if (Lower(ToUtf8(it->path().filename())).find(part) != std::string::npos) add(*it);
    }
    std::sort(items_.begin(), items_.end(), [](const Item& a, const Item& b) {
        return ByKindThenName(a.folder, a.name, b.folder, b.name);
    });
}

void ContentPanel::Tree(const fs::path& folder) {
    std::error_code       ec;
    std::vector<fs::path> below;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) below.push_back(it->path());
    std::sort(below.begin(), below.end());
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth;
    if (below.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    const bool chosen = folder == folder_;
    if (chosen) flags |= ImGuiTreeNodeFlags_Selected;
    if (folder == "assets") flags |= ImGuiTreeNodeFlags_DefaultOpen;
    if (chosen) ImGui::PushStyleColor(ImGuiCol_Header, se::theme::Selection);
    if (reveal_ && !chosen &&
        std::mismatch(folder.begin(), folder.end(), folder_.begin(), folder_.end()).first ==
            folder.end())
        ImGui::SetNextItemOpen(true);
    const std::string name = ToUtf8(folder.filename());
    const bool        open = ImGui::TreeNodeEx(name.c_str(), flags);
    if (chosen) ImGui::PopStyleColor();
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) Go(folder);
    if (open) {
        for (const auto& path : below) Tree(path);
        ImGui::TreePop();
    }
}

void ContentPanel::Open(Editor& editor, const Item& item) {
    if (item.folder) {
        Go(item.path);
    } else if (const auto look = LookOf(item.path, false); look.icon == ui::Icon::Scene) {
        editor.openScene(item.path);
    } else if (look.icon == ui::Icon::Code) {
        OpenCode({item.path, 1});
    }
}

void ContentPanel::Tile(Editor& editor, const Item& item, float width) {
    const Look   look    = LookOf(item.path, item.folder);
    const float  picture = width * 0.62f;
    const ImVec2 at      = ImGui::GetCursorScreenPos();
    const ImVec2 size{width, std::round(picture + ui::Em(2.7f))};  // (whole, for the clipper)
    ImGui::PushID(ToUtf8(item.path).c_str());
    ImGui::InvisibleButton("##tile", size);
    const bool   over = ImGui::IsItemHovered(), chosen = selected_ == item.path;
    ImDrawList*  list = ImGui::GetWindowDrawList();
    const ImVec2 end{at.x + size.x, at.y + size.y};
    list->AddRectFilled(at, end,
                        ImGui::GetColorU32(chosen ? se::theme::Selection
                                           : over ? se::theme::ControlOver
                                                  : se::theme::Header),
                        ui::Em(0.3f));
    list->AddRectFilled(at, {end.x, at.y + picture}, ImGui::GetColorU32(se::theme::Background),
                        ui::Em(0.3f), ImDrawFlags_RoundCornersTop);
    if (chosen) list->AddRect(at, end, ImGui::GetColorU32(se::theme::Accent), ui::Em(0.3f));
    ui::DrawIcon(list, look.icon, {at.x + width * 0.5f, at.y + picture * 0.5f}, picture * 0.55f,
                 ImGui::GetColorU32(look.color));

    // The name on one line, cut with "..." when it is too long.
    const float pad = ui::Em(0.45f);
    ImGui::RenderTextEllipsis(list, {at.x + pad, at.y + picture + ui::Em(0.25f)},
                              {end.x - pad, end.y}, end.x - pad, item.name.c_str(), nullptr,
                              nullptr);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
    list->AddText({at.x + pad, at.y + picture + ui::Em(1.6f)},
                  ImGui::GetColorU32(se::theme::TextMuted), look.kind);
    ImGui::PopFont();

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
        selected_ = item.path;
    const bool twice = over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (over) ImGui::SetItemTooltip("%s", ToUtf8(item.path).c_str());
    if (!item.folder && ImGui::BeginDragDropSource()) {
        const std::string path = ToUtf8(item.path);
        ImGui::SetDragDropPayload(kDragAsset, path.c_str(), path.size() + 1);
        ui::DrawIcon(ImGui::GetWindowDrawList(), look.icon,
                     {ImGui::GetCursorScreenPos().x + ui::Em(0.5f),
                      ImGui::GetCursorScreenPos().y + ui::Em(0.5f)},
                     ui::Em(), ImGui::GetColorU32(look.color));
        ImGui::Dummy({ui::Em(), ui::Em()});
        ImGui::SameLine();
        ImGui::TextUnformatted(item.name.c_str());
        ImGui::EndDragDropSource();
    }
    bool open = twice;
    if (ImGui::BeginPopupContextItem("##menu")) {
        if (ImGui::MenuItem(
                "Open", nullptr, false,
                item.folder || look.icon == ui::Icon::Scene || look.icon == ui::Icon::Code))
            open = true;
        if (ImGui::MenuItem("Show in Explorer")) ShowInFolder(item.path);
        if (ImGui::MenuItem("Copy path")) ImGui::SetClipboardText(ToUtf8(item.path).c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Rename", "F2")) Ask("Rename", item.path);
        if (ImGui::MenuItem("Delete", "Del")) Ask("Delete", item.path);
        ImGui::EndPopup();
    }
    ImGui::PopID();
    if (open) Open(editor, Item(item));  // (a copy: opening a folder reads the list again)
}

void ContentPanel::Import() {
    const auto files = PickFiles("Import files",
                                 {"Models, images, sounds",
                                  ".fbx .gltf .glb .obj .bin .png .jpg .jpeg .tga .hdr .bmp .wav "
                                  ".ogg .mp3 .mstmat .mstmap .mstscene"},
                                 {});
    for (const auto& file : files) {
        std::error_code ec;
        const fs::path  to = FreePath(folder_, file.stem(), file.extension());
        fs::copy_file(file, to, ec);
        if (ec) {
            SE_LOG_ERROR("Cannot import {}: {}", ToUtf8(file), ec.message());
        } else {
            se::Logger()->info("Imported {}", ToUtf8(to));
        }
    }
    readAt_ = {};
}

void ContentPanel::Popups() {
    if (popup_) ImGui::OpenPopup(popup_);
    popup_ = nullptr;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("Rename", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ui::Em(20));
        const bool enter =
            ui::InputText("##name", newName_, "Name",
                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const bool valid =
            !newName_.empty() && newName_.find_first_of("\\/:*?\"<>|") == std::string::npos;
        if (ui::PrimaryButton("Rename", {ui::Em(7), 0}, valid) || (enter && valid)) {
            fs::path to = target_.parent_path() / FromUtf8(newName_);
            to += target_.extension();
            std::error_code ec;
            if (fs::exists(to, ec) && to != target_) {
                SE_LOG_ERROR("Cannot rename: {} exists", ToUtf8(to));
            } else {
                fs::rename(target_, to, ec);
                if (ec) SE_LOG_ERROR("Cannot rename {}: {}", ToUtf8(target_), ec.message());
            }
            readAt_ = {};
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {ui::Em(7), 0})) ImGui::CloseCurrentPopup();
        ImGui::TextDisabled(*target_.begin() == "src"
                                ? "Files that include it by its old name will not find it."
                                : "Scenes that use the file by its old name will not find it.");
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            {0.5f, 0.5f});
    if (ImGui::BeginPopupModal("Delete", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Move %s to the Recycle Bin?", ToUtf8(target_).c_str());
        ImGui::Dummy({0, ui::Em(0.4f)});
        if (ui::PrimaryButton("Delete", {ui::Em(7), 0})) {
            if (!MoveToTrash(target_)) SE_LOG_ERROR("Cannot delete {}", ToUtf8(target_));
            readAt_ = {};
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {ui::Em(7), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void ContentPanel::Ask(const char* popup, const fs::path& path) {
    popup_   = popup;
    target_  = path;
    newName_ = ToUtf8(path.stem());
}

void ContentPanel::Draw(Editor& editor) {
    editor.filesFocused = false;
    if (!ImGui::Begin("Content Browser")) {
        ImGui::End();
        return;
    }
    Read();
    editor.filesFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (editor.filesFocused && !ImGui::GetIO().WantTextInput && !editor.document.Playing()) {
        for (const Item& item : items_) {
            if (item.path != selected_) continue;
            if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) Ask("Rename", item.path);
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) Ask("Delete", item.path);
        }
    }
    if (ui::TextButton("Import", ui::Icon::Import)) Import();
    ui::Space(0.35f);
    if (ui::TextButton("New folder", ui::Icon::Plus)) {
        std::error_code ec;
        const fs::path  made = FreePath(folder_, "New folder", "");
        fs::create_directory(made, ec);
        readAt_ = {};
        Ask("Rename", made);
    }
    // Where we are; each part goes back to it.
    ui::Space(0.8f);
    fs::path so, go;
    for (const auto& part : folder_) {
        so /= part;
        if (so != *folder_.begin())
            ui::Space(0.2f), ImGui::AlignTextToFramePadding(), ImGui::TextDisabled("/"),
                ui::Space(0.2f);
        ImGui::PushID(ToUtf8(so).c_str());
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::Button(ToUtf8(part).c_str())) go = so;
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - ui::Em(16)));
    if (ui::SearchBox("##search", search_, "Search", -1)) readAt_ = {};
    if (!go.empty()) Go(go);

    if (ImGui::BeginTable("split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                          ImGui::GetContentRegionAvail())) {
        ImGui::TableSetupColumn("folders", ImGuiTableColumnFlags_WidthFixed, ui::Em(12));
        ImGui::TableSetupColumn("files");
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("tree")) {
            Tree("assets");
            if (std::error_code ec; fs::is_directory("src", ec)) Tree("src");
            reveal_ = false;
        }
        ImGui::EndChild();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("tiles")) {
            const float width = ui::Em(7.6f), gap = std::round(ui::Em(0.5f));
            const int   columns = std::max(
                1, static_cast<int>((ImGui::GetContentRegionAvail().x + gap) / (width + gap)));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
            const auto       items = items_;
            const int        count = static_cast<int>(items.size());
            ImGuiListClipper clipper;  // (only the rows in view are drawn)
            clipper.Begin((count + columns - 1) / columns);
            while (clipper.Step()) {
                const int end = std::min(count, clipper.DisplayEnd * columns);
                for (int i = clipper.DisplayStart * columns; i < end; ++i) {
                    if (i % columns) ImGui::SameLine();
                    Tile(editor, items[i], width);
                }
            }
            ImGui::PopStyleVar();
            if (items.empty())
                ImGui::TextDisabled(search_.empty() ? "This folder is empty. Import files into it."
                                                    : "Nothing found.");
        }
        ImGui::EndChild();
        ImGui::EndTable();
    }
    Popups();
    ImGui::End();
}

}  // namespace mst
