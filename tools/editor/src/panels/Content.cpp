#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

#include "../CodeEditor.h"
#include "Panels.h"
#include "engine/Log.h"
#include "engine/animation/graph/GraphAsset.h"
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

// A long name loses its middle: names that begin alike are told apart by their end.
std::string Fitted(const std::string& name, float room) {
    const auto wide = [&](size_t from, size_t to) {
        return ImGui::CalcTextSize(name.data() + from, name.data() + to).x;
    };
    const auto inside = [&](size_t at) {  // of a letter of several bytes
        return at > 0 && at < name.size() && (static_cast<unsigned char>(name[at]) & 0xc0) == 0x80;
    };
    if (wide(0, name.size()) <= room) return name;
    room -= ImGui::CalcTextSize("...").x;
    size_t head = 0, tail = name.size();
    for (size_t next = 1; next < name.size(); head = next++) {
        while (inside(next)) ++next;
        if (wide(0, next) > room * 0.5f) break;
    }
    const float rest = room - wide(0, head);
    for (size_t next = name.size() - 1; next > head; tail = next--) {
        while (inside(next)) --next;
        if (wide(next, name.size()) > rest) break;
    }
    return name.substr(0, head) + "..." + name.substr(tail);
}

// A folder with what is in it looking out: up to two pictures, or a sheet when it holds other
// files.
void DrawFolder(ImDrawList* list, ImVec2 low, ImVec2 high, const std::vector<AssetPreview>& inside,
                bool empty) {
    const float wide = high.x - low.x, tall = high.y - low.y, round = wide * 0.06f;
    const auto  at = [&](float x, float y) { return ImVec2(low.x + wide * x, low.y + tall * y); };
    const auto  color = [&](unsigned rgb) {
        return ImGui::GetColorU32(se::theme::Fade(se::theme::Hex(rgb), empty ? 0.55f : 1.0f));
    };
    list->AddRectFilled(at(0, 0), at(0.44f, 0.5f), color(0xb0701f), round);
    list->AddRectFilled(at(0, 0.12f), at(1, 1), color(0xb0701f), round);
    const auto sheet = [&](float x0, float y0, float x1, const AssetPreview* one) {
        const ImVec2 a = at(x0, y0), b = at(x1, 0.9f);
        list->AddRectFilled(
            a, b, ImGui::GetColorU32(one ? se::theme::Hex(0x34383f) : se::theme::Hex(0xe4e6ea)),
            round * 0.5f);
        if (!one) return;
        // As wide as the sheet, from the picture's top.
        const float room = (b.y - a.y) / (b.x - a.x),
                    has  = static_cast<float>(one->height) / static_cast<float>(one->width);
        const ImVec2 to  = has >= room ? b : ImVec2(b.x, a.y + (b.x - a.x) * has);
        list->AddImageRounded(static_cast<ImTextureID>(one->texture), a, to, {0, 0},
                              {1, std::min(1.0f, room / has)}, IM_COL32_WHITE, round * 0.5f);
    };
    if (inside.size() > 1) sheet(0.30f, 0.05f, 0.93f, &inside[1]);
    if (!inside.empty()) {
        sheet(0.07f, 0.18f, inside.size() > 1 ? 0.70f : 0.93f, &inside[0]);
    } else if (!empty) {
        sheet(0.09f, 0.20f, 0.91f, nullptr);
    }
    // The front, a little lighter at the top.
    const float top = inside.empty() ? 0.32f : 0.62f;
    list->AddRectFilled(at(0, top), at(1, 1), color(0xe0942f), round);
    list->AddRectFilledMultiColor(at(0.0f, top + 0.06f), at(1, 0.94f), color(0xf2a33c),
                                  color(0xf2a33c), color(0xe0942f), color(0xe0942f));
    list->AddRectFilled(at(0, top), at(1, top + 0.12f), color(0xf2a33c), round,
                        ImDrawFlags_RoundCornersTop);
}

// The same, small, for lists.
void DrawSmallFolder(ImDrawList* list, ImVec2 center, float size, bool open) {
    const float  half = size * 0.5f;
    const ImVec2 low(center.x - half, center.y - half * 0.8f),
        high(center.x + half, center.y + half * 0.8f);
    const ImU32 back  = ImGui::GetColorU32(se::theme::Hex(0xb0701f)),
                front = ImGui::GetColorU32(open ? se::theme::Hex(0xf7b55c) : se::theme::Accent);
    const float round = size * 0.1f, tall = high.y - low.y;
    list->AddRectFilled(low, {low.x + size * 0.46f, high.y}, back, round);
    list->AddRectFilled({low.x, low.y + tall * 0.15f}, high, back, round);
    list->AddRectFilled({low.x, low.y + tall * (open ? 0.42f : 0.28f)}, high, front, round);
}

}  // namespace

const ContentPanel::Folder& ContentPanel::In(const fs::path& folder) {
    Folder&    known = known_[ToUtf8(folder)];
    const auto now   = std::chrono::steady_clock::now();
    if (known.looked.time_since_epoch().count() != 0 &&
        now - known.looked < std::chrono::seconds(1))
        return known;
    std::error_code ec;
    const auto      time  = fs::last_write_time(folder, ec);
    const bool      first = known.looked.time_since_epoch().count() == 0;
    known.looked          = now;
    if (!first && time == known.time) return known;
    known = {.time = time, .looked = now};
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        ++known.count;
        if (std::error_code no; it->is_directory(no)) {
            known.folders.push_back(it->path());
        } else if (HasPreview(it->path())) {
            known.shown.push_back(it->path());
        }
    }
    std::sort(known.folders.begin(), known.folders.end(), [](const auto& a, const auto& b) {
        return Lower(ToUtf8(a.filename())) < Lower(ToUtf8(b.filename()));
    });
    std::sort(known.shown.begin(), known.shown.end());
    if (known.shown.size() > 2) known.shown.resize(2);
    return known;
}

void ContentPanel::Go(const fs::path& folder) {
    if (folder != folder_) back_.push_back(folder_), forward_.clear();
    folder_ = folder;
    reveal_ = true;
    selected_.clear();
    search_.clear();
    readAt_ = {};
}

// Back, or forward again.
void ContentPanel::Step(std::vector<fs::path>& from, std::vector<fs::path>& to) {
    if (from.empty()) return;
    to.push_back(folder_);
    folder_ = from.back();
    from.pop_back();
    reveal_ = true;
    selected_.clear();
    search_.clear();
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
    const auto         below = In(folder).folders;  // (a copy: the ones below are read too)
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth |
                               ImGuiTreeNodeFlags_FramePadding |
                               ImGuiTreeNodeFlags_DrawLinesToNodes;
    if (below.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    const bool chosen = folder == folder_;
    if (chosen) flags |= ImGuiTreeNodeFlags_Selected;
    if (!folder.has_parent_path()) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    if (chosen) ImGui::PushStyleColor(ImGuiCol_Header, se::theme::Selection);
    if (reveal_ && !chosen &&
        std::mismatch(folder.begin(), folder.end(), folder_.begin(), folder_.end()).first ==
            folder.end())
        ImGui::SetNextItemOpen(true);
    const std::string name = ToUtf8(folder.filename());
    const ImVec2      at   = ImGui::GetCursorScreenPos();
    const bool        open = ImGui::TreeNodeEx(name.c_str(), flags, "      %s", name.c_str());
    if (chosen) ImGui::PopStyleColor();
    DrawSmallFolder(ImGui::GetWindowDrawList(),
                    {at.x + ImGui::GetTreeNodeToLabelSpacing() + ui::Em(0.55f),
                     at.y + ImGui::GetFrameHeight() * 0.5f},
                    ui::Em(1.05f), open && !below.empty());
    if (reveal_ && chosen) ImGui::SetScrollHereY();
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen() && !chosen) Go(folder);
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
    } else if (look.icon == ui::Icon::Person) {
        editor.openGraph(item.path);
    } else if (look.icon == ui::Icon::Code) {
        OpenCode({item.path, 1});
    }
}

void ContentPanel::Picture(Editor& editor, const Item& item, ImVec2 low, ImVec2 high) {
    ImDrawList*  list = ImGui::GetWindowDrawList();
    const ImVec2 room(high.x - low.x, high.y - low.y);
    const ImVec2 middle((low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f);
    if (item.folder) {
        if (room.y < ui::Em(2.5f)) {
            DrawSmallFolder(list, middle, room.y * 0.95f, false);
            return;
        }
        const Folder&             in = In(item.path);
        std::vector<AssetPreview> inside;
        const auto                look = [&](const std::vector<fs::path>& files) {
            for (const auto& path : files)
                if (const auto& one = editor.previews.Get(path); one.texture && inside.size() < 2)
                    inside.push_back(one);
        };
        look(in.shown);
        // Only folders in it: a picture of the first ones.
        if (in.shown.empty())
            for (size_t i = 0; i < std::min<size_t>(in.folders.size(), 2); ++i)
                look(In(in.folders[i]).shown);
        const float wide = std::min(room.x * 0.78f, room.y * 0.84f * 1.25f), tall = wide / 1.25f;
        DrawFolder(list, {middle.x - wide * 0.5f, middle.y - tall * 0.5f},
                   {middle.x + wide * 0.5f, middle.y + tall * 0.5f}, inside, in.count == 0);
        return;
    }
    const auto& picture = editor.previews.Get(item.path);
    // (Bones are too thin to be seen that small.)
    if (picture.texture && !(picture.kind == "Animation" && room.y < ui::Em(2.5f))) {
        DrawFitted(list, picture.texture, picture.width, picture.height, low, high, ui::Em(0.15f));
        return;
    }
    const AssetLook look = LookOf(item.path, false);
    ui::DrawIcon(list, picture.kind == "Animation" ? ui::Icon::Person : look.icon, middle,
                 std::min(room.x, room.y) * (room.y < ui::Em(2.5f) ? 0.8f : 0.55f),
                 ImGui::GetColorU32(se::theme::Fade(look.color, picture.ready ? 1.0f : 0.35f)));
}

void ContentPanel::Tile(Editor& editor, const Item& item, ImVec2 size, bool line) {
    const AssetLook look = LookOf(item.path, item.folder);
    const ImVec2    at   = ImGui::GetCursorScreenPos();
    const ImVec2    end{at.x + size.x, at.y + size.y};
    ImGui::PushID(ToUtf8(item.path).c_str());
    const bool pressed = ImGui::InvisibleButton("##tile", size, ImGuiButtonFlags_EnableNav);
    const bool over = ImGui::IsItemHovered(), chosen = selected_ == item.path;
    // What the second line says: in a search, where the file is.
    std::string kind = look.kind;
    if (!search_.empty()) {
        kind = ToUtf8(item.path.parent_path());
    } else if (item.folder) {
        const size_t count = In(item.path).count;
        kind = count == 0 ? "Empty" : std::to_string(count) + (count == 1 ? " item" : " items");
    } else if (const auto& own = editor.previews.Get(item.path).kind; !own.empty()) {
        kind = own;
    }
    ImDrawList* list  = ImGui::GetWindowDrawList();
    const float round = ui::Em(0.3f), pad = ui::Em(0.45f);
    // A folder has no card of its own: it is told from the files at a glance.
    const bool card = !item.folder && !line;
    if (chosen || over || card)
        list->AddRectFilled(at, end,
                            ImGui::GetColorU32(chosen ? se::theme::Selection
                                               : over ? se::theme::ControlOver
                                                      : se::theme::Header),
                            round);
    const auto name = [&](ImVec2 low, float right) {
        // The extension goes first: the kind is written below.
        std::string text = item.name;
        if (!line && !item.folder && ImGui::CalcTextSize(text.c_str()).x > right - low.x)
            text = ToUtf8(item.path.stem());
        list->AddText(low, ImGui::GetColorU32(ImGuiCol_Text), Fitted(text, right - low.x).c_str());
    };
    if (line) {
        const float side = size.y - ui::Em(0.3f);
        Picture(editor, item, {at.x + pad, at.y + ui::Em(0.15f)},
                {at.x + pad + side, at.y + ui::Em(0.15f) + side});
        const float y = at.y + (size.y - ui::Em()) * 0.5f, second = at.x + size.x * 0.66f;
        name({at.x + pad * 2 + side, y}, second - pad);
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        ImGui::RenderTextEllipsis(list, {second, y}, {end.x - pad, end.y}, end.x - pad,
                                  kind.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
    } else {
        const float picture = size.y - ui::Em(2.7f);
        if (card) {
            list->AddRectFilled(at, {end.x, at.y + picture},
                                ImGui::GetColorU32(se::theme::Background), round,
                                ImDrawFlags_RoundCornersTop);
            // The kind, by its color.
            list->AddRectFilled({at.x, at.y + picture - std::max(2.0f, ui::Em(0.12f))},
                                {end.x, at.y + picture},
                                ImGui::GetColorU32(se::theme::Fade(look.color, 0.75f)));
        }
        const float edge = ui::Em(0.25f);
        Picture(editor, item, {at.x + edge, at.y + edge}, {end.x - edge, at.y + picture - edge});
        name({at.x + pad, at.y + picture + ui::Em(0.25f)}, end.x - pad);
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        list->AddText({at.x + pad, at.y + picture + ui::Em(1.85f)},
                      ImGui::GetColorU32(ImGuiCol_Text), Fitted(kind, size.x - pad * 2).c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    if (chosen) list->AddRect(at, end, ImGui::GetColorU32(se::theme::Accent), round);

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
        selected_ = item.path;
    // The Inspector shows it once the button is up: a drag to a component's field leaves the entity
    // there. The arrow keys choose too.
    const bool byMouse = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const bool byKeys  = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible && !chosen;
    if ((pressed && byMouse && !ImGui::GetDragDropPayload()) || byKeys) {
        selected_ = item.path;
        editor.document.Select({});
        editor.asset = item.path;
    }
    bool open =
        (over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) || (pressed && !byMouse);
    if (over && !ImGui::GetDragDropPayload())
        ImGui::SetItemTooltip("%s", ToUtf8(item.path).c_str());
    if (!item.folder && ImGui::BeginDragDropSource()) {
        const std::string path = ToUtf8(item.path);
        ImGui::SetDragDropPayload(kDragAsset, path.c_str(), path.size() + 1);
        const float  side = ui::Em(4);
        const ImVec2 low  = ImGui::GetCursorScreenPos();
        Picture(editor, item, low, {low.x + side, low.y + side});
        ImGui::Dummy({side, side});
        ImGui::TextUnformatted(item.name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginPopupContextItem("##menu")) {
        if (ImGui::MenuItem("Open", nullptr, false,
                            item.folder || look.icon == ui::Icon::Scene ||
                                look.icon == ui::Icon::Code || look.icon == ui::Icon::Person))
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

void ContentPanel::NewFolder() {
    std::error_code ec;
    const fs::path  made = FreePath(folder_, "New folder", "");
    fs::create_directory(made, ec);
    readAt_ = {};
    Ask("Rename", made);
}

void ContentPanel::NewGraph() {
    const fs::path made = FreePath(folder_, "New animation", se::anim::GraphAsset::kExtension);
    std::string    error;
    readAt_ = {};
    if (se::anim::GraphAsset::New().Save(made, &error)) {
        Ask("Rename", made);
    } else {
        SE_LOG_ERROR("{}", error);
    }
}

void ContentPanel::Popups(Editor& editor) {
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
                if (ec) {
                    SE_LOG_ERROR("Cannot rename {}: {}", ToUtf8(target_), ec.message());
                } else {
                    if (selected_ == target_) selected_ = to;
                    if (editor.asset == target_) editor.asset = to;
                    if (editor.graph == target_) editor.graph = to;
                }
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

// Where we are. A part goes back to it, the arrow after it lists what is in it.
void ContentPanel::Crumbs(float width) {
    std::vector<fs::path> parts;
    for (fs::path so; const auto& part : folder_) parts.push_back(so /= part);
    const float arrow = ui::Em(1.1f);
    const auto  wide  = [&](const fs::path& path) {
        return ImGui::CalcTextSize(ToUtf8(path.filename()).c_str()).x +
               ImGui::GetStyle().FramePadding.x * 2 + arrow;
    };
    // The first ones give way when there is no room.
    float  all   = 0.0f;
    size_t first = 0;
    for (const auto& path : parts) all += wide(path);
    while (all > width && first + 1 < parts.size()) all -= wide(parts[first++]);
    fs::path go;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    if (first > 0) {
        if (ImGui::Button("...")) ImGui::OpenPopup("hidden");
        if (ImGui::BeginPopup("hidden")) {
            for (size_t i = 0; i < first; ++i)
                if (ImGui::MenuItem(ToUtf8(parts[i].filename()).c_str())) go = parts[i];
            ImGui::EndPopup();
        }
        ImGui::SameLine(0, 0);
    }
    for (size_t i = first; i < parts.size(); ++i) {
        const bool last = i + 1 == parts.size();
        ImGui::PushID(static_cast<int>(i));
        if (i > first) ImGui::SameLine(0, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, last ? se::theme::Text : se::theme::TextMuted);
        if (ImGui::Button(ToUtf8(parts[i].filename()).c_str())) go = parts[i];
        ImGui::PopStyleColor();
        const auto& below = In(parts[i]).folders;
        if (!below.empty()) {
            ImGui::SameLine(0, 0);
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            const float  high = ImGui::GetFrameHeight(), u = ui::Em(0.22f);
            if (ImGui::InvisibleButton("##below", {arrow, high})) ImGui::OpenPopup("below");
            const ImVec2 mid(at.x + arrow * 0.5f, at.y + high * 0.5f);
            const ImU32  color = ImGui::GetColorU32(ImGui::IsItemHovered() ? se::theme::Accent
                                                                           : se::theme::TextMuted);
            ImGui::GetWindowDrawList()->AddLine({mid.x - u * 0.5f, mid.y - u},
                                                {mid.x + u * 0.5f, mid.y}, color, ui::Em(0.09f));
            ImGui::GetWindowDrawList()->AddLine(
                {mid.x + u * 0.5f, mid.y}, {mid.x - u * 0.5f, mid.y + u}, color, ui::Em(0.09f));
            if (ImGui::BeginPopup("below")) {
                for (const auto& path : below)
                    if (ImGui::MenuItem(ToUtf8(path.filename()).c_str())) go = path;
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    ImGui::PopStyleColor();
    if (!go.empty()) Go(go);
}

void ContentPanel::Toolbar() {
    if (ui::TextButton("Import", ui::Icon::Import)) Import();
    ui::Space(0.35f);
    if (ui::TextButton("New folder", ui::Icon::Plus)) NewFolder();
    ui::VerticalLine();
    if (ui::IconButton("##back", ui::Icon::Back, "Back", false, !back_.empty()))
        Step(back_, forward_);
    ui::Space(0.1f);
    if (ui::IconButton("##forward", ui::Icon::Forward, "Forward", false, !forward_.empty()))
        Step(forward_, back_);
    ui::Space(0.1f);
    if (ui::IconButton("##up", ui::Icon::Up, "Up a folder", false, folder_.has_parent_path()))
        Go(folder_.parent_path());
    ui::Space(0.4f);
    const float right = ui::Em(20.5f);
    const float room  = ImGui::GetContentRegionAvail().x - right;
    Crumbs(room);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - right));
    ImGui::SetNextItemWidth(ui::Em(5.5f));
    ImGui::SliderFloat("##size", &tile_, 4.0f, 14.0f, "", ImGuiSliderFlags_AlwaysClamp);
    ui::Tip("Size of the pictures. The smallest makes a list.");
    ui::Space(0.5f);
    if (ui::SearchBox("##search", search_, "Search", -1)) readAt_ = {};
}

void ContentPanel::Files(Editor& editor) {
    const bool  line = tile_ < 5.0f;
    const float gap  = line ? 0.0f : std::round(ui::Em(0.5f)),
                room = ImGui::GetContentRegionAvail().x;
    // (Whole heights, for the clipper.)
    const float  width = line ? room : ui::Em(tile_);
    const ImVec2 size{width, std::round(line ? ui::Em(1.9f) : width * 0.72f + ui::Em(2.7f))};
    const int    columns = line ? 1 : std::max(1, static_cast<int>((room + gap) / (width + gap)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    const auto       items = items_;
    const int        count = static_cast<int>(items.size());
    ImGuiListClipper clipper;  // (only the rows in view are drawn)
    clipper.Begin((count + columns - 1) / columns);
    while (clipper.Step()) {
        const int end = std::min(count, clipper.DisplayEnd * columns);
        for (int i = clipper.DisplayStart * columns; i < end; ++i) {
            if (i % columns) ImGui::SameLine();
            Tile(editor, items[i], size, line);
        }
    }
    ImGui::PopStyleVar();
    if (items.empty())
        ImGui::TextDisabled(search_.empty() ? "This folder is empty. Import files into it."
                                            : "Nothing found.");
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        selected_.clear(), editor.asset.clear();
    if (ImGui::BeginPopupContextWindow(
            "##folder", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        if (ImGui::MenuItem("New folder")) NewFolder();
        if (ImGui::MenuItem("New animation graph", nullptr, false, *folder_.begin() == "assets"))
            NewGraph();
        if (ImGui::MenuItem("Import...")) Import();
        if (ImGui::MenuItem("Show in Explorer")) ShowInFolder(folder_);
        ImGui::EndPopup();
    }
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
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) && folder_.has_parent_path())
            Go(folder_.parent_path());
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
        // The mouse's side buttons.
        if (ImGui::IsMouseClicked(3)) Step(back_, forward_);
        if (ImGui::IsMouseClicked(4)) Step(forward_, back_);
    }
    Toolbar();
    if (ImGui::BeginTable("split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                          ImGui::GetContentRegionAvail())) {
        ImGui::TableSetupColumn("folders", ImGuiTableColumnFlags_WidthFixed, ui::Em(14));
        ImGui::TableSetupColumn("files");
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("tree")) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                ImVec2(ImGui::GetStyle().FramePadding.x, ui::Em(0.18f)));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
            const bool reveal = reveal_;
            Tree("assets");
            if (std::error_code ec; fs::is_directory("src", ec)) Tree("src");
            if (reveal) reveal_ = false;
            ImGui::PopStyleVar(2);
        }
        ImGui::EndChild();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("tiles")) Files(editor);
        ImGui::EndChild();
        ImGui::EndTable();
    }
    Popups(editor);
    ImGui::End();
}

}  // namespace mst
