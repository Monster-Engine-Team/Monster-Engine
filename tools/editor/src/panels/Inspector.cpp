#include <algorithm>
#include <map>

#include "../CodeEditor.h"
#include "../InterfaceTools.h"
#include "Panels.h"
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

// One number of a vector, with its axis' color at the left.
bool Axis(const char* id, float& value, float step, const ImVec4& color, float width) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::DragFloat(id, &value, step, 0, 0, "%.3g");
    ImGui::GetWindowDrawList()->AddRectFilled(
        at, {at.x + ui::Em(0.2f), at.y + ImGui::GetFrameHeight()}, ImGui::GetColorU32(color),
        ImGui::GetStyle().FrameRounding, ImDrawFlags_RoundCornersLeft);
    return changed;
}

bool DrawVector(float* v, int count, float step) {
    static const ImVec4 colors[4] = {se::theme::AxisX, se::theme::AxisY, se::theme::AxisZ,
                                     se::theme::TextMuted};
    static const char*  ids[4]    = {"##x", "##y", "##z", "##w"};
    const float         gap       = ui::Em(0.25f);
    const float width = (ImGui::GetContentRegionAvail().x - gap * static_cast<float>(count - 1)) /
                        static_cast<float>(count);
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine(0, gap);
        changed |= Axis(ids[i], v[i], step, colors[i], width);
    }
    return changed;
}

bool DrawEntity(Editor& editor, se::Entity& value) {
    auto&      scene   = editor.document.Scene();
    const bool valid   = value.IsValid() && scene.GetRegistry().valid(value.GetHandle());
    const auto name    = [](se::Entity e) { return e.GetComponent<se::NameComponent>().Name; };
    bool       changed = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##entity", valid ? name(value).c_str() : "None")) {
        if (ImGui::Selectable("None", !valid)) value = {}, changed = true;
        for (se::Entity e : se::SceneFile::InOrder(scene)) {
            ImGui::PushID(static_cast<int>(entt::to_integral(e.GetHandle())));
            if (ImGui::Selectable(name(e).c_str(), valid && value == e)) value = e, changed = true;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const auto* payload = ImGui::AcceptDragDropPayload(kDragEntity))
            value   = se::Entity(*static_cast<const entt::entity*>(payload->Data), &scene),
            changed = true;
        ImGui::EndDragDropTarget();
    }
    return changed;
}

bool DrawValue(Editor& editor, const se::ComponentField& f, void* component) {
    void*      p      = f.at(component);
    const bool ranged = f.max > f.min;
    ImGui::SetNextItemWidth(-1);
    switch (f.type) {
        case se::FieldType::Bool:
            return ImGui::Checkbox("##bool", static_cast<bool*>(p));
        case se::FieldType::Int: {
            int64_t       v    = f.GetInt(component);
            const int     bits = f.bytes * 8;
            const int64_t low  = ranged ? static_cast<int64_t>(f.min)
                                 : f.isSigned
                                     ? (bits == 64 ? INT64_MIN : -(int64_t(1) << (bits - 1)))
                                     : 0;
            const int64_t high = ranged       ? static_cast<int64_t>(f.max)
                                 : bits == 64 ? INT64_MAX
                                              : (int64_t(1) << (f.isSigned ? bits - 1 : bits)) - 1;
            if (!ImGui::DragScalar("##int", ImGuiDataType_S64, &v, 0.1f, &low, &high, "%lld",
                                   ImGuiSliderFlags_AlwaysClamp))
                return false;
            f.SetInt(component, v);
            return true;
        }
        case se::FieldType::Float:
            return ImGui::DragFloat("##float", static_cast<float*>(p), f.step,
                                    static_cast<float>(f.min), static_cast<float>(f.max), "%.3f",
                                    ranged ? ImGuiSliderFlags_AlwaysClamp : 0);
        case se::FieldType::Vector2:
            return DrawVector(static_cast<float*>(p), 2, f.step);
        case se::FieldType::Vector3:
            if (f.isColor)
                return ImGui::ColorEdit3("##color", static_cast<float*>(p),
                                         ImGuiColorEditFlags_Float);
            return DrawVector(static_cast<float*>(p), 3, f.step);
        case se::FieldType::Vector4:
            if (f.isColor)
                return ImGui::ColorEdit4("##color", static_cast<float*>(p),
                                         ImGuiColorEditFlags_Float);
            return DrawVector(static_cast<float*>(p), 4, f.step);
        case se::FieldType::String: {
            auto& text = *static_cast<std::string*>(p);
            if (!f.files.empty()) return FileField(editor, f.files, text);
            if (f.isMultiline) return ui::TextArea("##text", text, 3.5f);
            if (f.options.empty()) return ui::TextField("##text", text);
            bool changed = false;
            if (ImGui::BeginCombo("##option", text.empty() ? "None" : text.c_str())) {
                for (const auto& option : f.options)
                    if (ImGui::Selectable(option.c_str(), option == text))
                        text = option, changed = true;
                ImGui::EndCombo();
            }
            return changed;
        }
        case se::FieldType::Enum: {
            const int64_t     v     = f.GetInt(component);
            const bool        known = v >= 0 && v < static_cast<int64_t>(f.options.size());
            const std::string now   = known ? f.options[static_cast<size_t>(v)] : std::to_string(v);
            bool              changed = false;
            if (ImGui::BeginCombo("##enum", now.c_str())) {
                for (size_t i = 0; i < f.options.size(); ++i)
                    if (ImGui::Selectable(f.options[i].c_str(), static_cast<int64_t>(i) == v))
                        f.SetInt(component, static_cast<int64_t>(i)), changed = true;
                ImGui::EndCombo();
            }
            return changed;
        }
        case se::FieldType::Entity:
            return DrawEntity(editor, *static_cast<se::Entity*>(p));
    }
    return false;
}

}  // namespace

bool HasExtension(const std::string& list, const fs::path& file) {
    std::string extension = ToUtf8(file.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return !extension.empty() &&
           (" " + list + " ").find(" " + extension + " ") != std::string::npos;
}

bool FileField(Editor& editor, const std::string& extensions, std::string& value) {
    const float browse = ImGui::GetFrameHeight() * 1.15f;
    ImGui::SetNextItemWidth(-browse - ui::Em(0.3f));
    bool changed = ui::TextField("##file", value, "None");
    if (!value.empty() && ImGui::BeginItemTooltip()) {
        const auto& picture = editor.previews.Get(FromUtf8(value));
        if (picture.texture) {
            const float  side = ui::Em(9);
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            DrawFitted(ImGui::GetWindowDrawList(), picture.texture, picture.width, picture.height,
                       at, {at.x + side, at.y + side});
            ImGui::Dummy({side, side});
        }
        ImGui::TextUnformatted(value.c_str());
        ImGui::EndTooltip();
    }
    if (ImGui::BeginDragDropTarget()) {
        const auto* payload = ImGui::GetDragDropPayload();
        if (payload && payload->IsDataType(kDragAsset)) {
            const std::string path = static_cast<const char*>(payload->Data);
            if (HasExtension(extensions, FromUtf8(path)) &&
                ImGui::AcceptDragDropPayload(kDragAsset))
                value = path, changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine(0, ui::Em(0.3f));
    if (ui::IconButton("##browse", ui::Icon::Folder, "Choose a file of the project")) {
        const auto picked = PickFiles("Choose a file", {"Files", extensions}, "assets");
        if (!picked.empty()) {
            std::error_code ec;
            const fs::path  inside = fs::relative(picked[0], fs::current_path(), ec);
            if (ec || inside.empty() || *inside.begin() == "..") {
                SE_LOG_ERROR("{} is outside the project: import it in the Content Browser first",
                             ToUtf8(picked[0]));
            } else {
                value = ToUtf8(inside), changed = true;
            }
        }
    }
    return changed;
}

// All of them, or the one named.
static bool Fields(Editor& editor, const se::ComponentType& type, void* component,
                   const std::string& only) {
    if (!ImGui::BeginTable("fields", 2, ImGuiTableFlags_SizingFixedFit)) return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.36f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.64f);
    bool changed = false;
    for (const auto& field : type.fields) {
        if (!only.empty() && field.name != only) continue;
        ImGui::PushID(field.name.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        const std::string label = ui::Readable(field.name);
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        ImGui::TextUnformatted(label.c_str());
        ImGui::PopStyleColor();
        if (ImGui::GetItemRectSize().x > ImGui::GetColumnWidth()) ui::Tip(label.c_str());
        ImGui::TableNextColumn();
        changed |= DrawValue(editor, field, component);
        ImGui::PopID();
    }
    ImGui::EndTable();
    return changed;
}

void InspectorPanel::Component(Editor& editor, se::Entity entity, const se::ComponentType& type,
                               void* component) {
    ImGui::PushID(type.name.c_str());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ImGui::GetStyle().FramePadding.x, ui::Em(0.32f)));
    const bool open =
        ImGui::CollapsingHeader(ui::Readable(type.name).c_str(),
                                ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float  side = max.y - min.y;
    ImGui::OpenPopupOnItemClick("##menu", ImGuiPopupFlags_MouseButtonRight);
    const bool ours = !type.module.empty();  // in the project's DLL, not in the engine
    if (ours && ImGui::IsItemHovered()) {
        ui::Tip("Double-click opens its code");
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            OpenCode(FindComponentCode(type.name));
    }
    ImGui::PopStyleVar();

    if (ours) {
        const char*  tag  = "Game code";
        const ImVec2 text = ImGui::CalcTextSize(tag);
        const ImVec2 at{max.x - side * 1.3f - text.x - ui::Em(0.8f),
                        min.y + (side - text.y) * 0.5f - ui::Em(0.08f)};
        ImGui::GetWindowDrawList()->AddRectFilled(
            {at.x - ui::Em(0.4f), at.y - ui::Em(0.05f)},
            {at.x + text.x + ui::Em(0.4f), at.y + text.y + ui::Em(0.15f)},
            ImGui::GetColorU32(se::theme::Selection), ui::Em(0.3f));
        ImGui::GetWindowDrawList()->AddText(at, ImGui::GetColorU32(se::theme::Accent), tag);
    }
    const ImVec2 after = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(
        {max.x - side * 1.15f, min.y + (side - ImGui::GetFrameHeight()) * 0.5f});
    if (ui::IconButton("##more", ui::Icon::More, "Options")) ImGui::OpenPopup("##menu");
    if (ImGui::BeginPopup("##menu")) {
        if (ours && ImGui::MenuItem("Open the code")) OpenCode(FindComponentCode(type.name));
        if (ImGui::MenuItem("Copy values"))
            copiedType_ = type.name, copied_ = se::SceneFile::WriteComponent(type, component);
        if (ImGui::MenuItem("Paste values", nullptr, false, copiedType_ == type.name)) {
            se::SceneFile::ReadComponent(type, component, copied_);
            if (type.changed) type.changed(entity, component);
            editor.document.Touch();
        }
        if (ImGui::MenuItem("Remove", nullptr, false, type.removable)) {
            editor.next = [&editor, entity, name = type.name] {
                if (const auto* t = se::ComponentRegistry::Get().Find(name)) t->remove(entity);
                editor.document.Touch();
            };
        }
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(after);
    ImGui::Dummy({0, 0});

    if (open && type.name == "RectTransform") {
        if (Rect(editor, entity)) editor.document.Touch();
    } else if (open) {
        const auto fields = [&](const std::string& only) {
            return Fields(editor, type, component, only);
        };
        if (!editor.extensions.Inspect(entity, type, component, fields) && fields("")) {
            if (type.changed) type.changed(entity, component);
            editor.document.Touch();
        }
    }
    ImGui::Dummy({0, ui::Em(0.15f)});
    ImGui::PopID();
}

// Where the element is held, as a picture: the parent, and the lines the anchors are on.
static bool AnchorButton(const char* id, const glm::vec2& min, const glm::vec2& max, bool on,
                         float side) {
    const ImVec2 at      = ImGui::GetCursorScreenPos();
    const bool   pressed = ImGui::InvisibleButton(id, {side, side});
    ImDrawList*  list    = ImGui::GetWindowDrawList();
    const ImU32  line    = ImGui::GetColorU32(on ? se::theme::Accent : se::theme::TextMuted);
    if (ImGui::IsItemHovered() || on)
        list->AddRectFilled(at, {at.x + side, at.y + side},
                            ImGui::GetColorU32(on ? se::theme::Selection : se::theme::ControlOver),
                            ui::Em(0.2f));
    const float pad = side * 0.2f, room = side - pad * 2;
    list->AddRect({at.x + pad, at.y + pad}, {at.x + side - pad, at.y + side - pad},
                  ImGui::GetColorU32(se::theme::BorderHigh));
    // The element: stretched, or a small box at its anchor.
    glm::vec2 low, high;
    for (int i = 0; i < 2; ++i) {
        const bool wide = max[i] > min[i];
        low[i]          = wide ? 0.12f : min[i] * 0.58f + 0.05f;
        high[i]         = wide ? 0.88f : low[i] + 0.32f;
    }
    list->AddRectFilled({at.x + pad + low.x * room, at.y + pad + low.y * room},
                        {at.x + pad + high.x * room, at.y + pad + high.y * room}, line);
    return pressed;
}

bool InspectorPanel::Rect(Editor& editor, se::Entity entity) {
    auto&      rect = entity.GetComponent<se::UIRectComponent>();
    PlaceOfUI  place;
    const bool placed  = Place(editor.document.Scene(), editor.uiScreen, entity, place);
    bool       changed = false;
    if (placed && place.inLayout) {
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        ImGui::TextWrapped("Its parent's Layout places it, and uses its size.");
        ImGui::PopStyleColor();
    }
    if (!ImGui::BeginTable("rect", 2, ImGuiTableFlags_SizingFixedFit)) return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.36f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.64f);
    const auto row = [](const char* label) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, se::theme::TextMuted);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
    };
    const glm::vec2 min(rect.AnchorMin), max(rect.AnchorMax);
    row("Anchors");
    const float side = ui::Em(2.6f);
    if (AnchorButton("##anchors", min, max, ImGui::IsPopupOpen("presets"), side))
        ImGui::OpenPopup("presets");
    ui::Tip("Where in its parent the element is held");
    if (ImGui::BeginPopup("presets")) {
        ImGui::Checkbox("Move it there too", &moveToAnchor_);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const auto low = [](int i) { return i == 3 ? 0.0f : static_cast<float>(i) * 0.5f; };
                const glm::vec2 a(low(x), low(y)), b(x == 3 ? 1.0f : a.x, y == 3 ? 1.0f : a.y);
                if (x) ImGui::SameLine(0, ui::Em(x == 3 ? 0.6f : 0.15f));
                ImGui::PushID(y * 4 + x);
                if (AnchorButton("##preset", a, b, a == min && b == max, side) && placed) {
                    const glm::vec2 pivot =
                        moveToAnchor_ ? glm::vec2(x == 3 ? 0.5f : a.x, y == 3 ? 0.5f : a.y)
                                      : glm::vec2(rect.Pivot);
                    SetAnchors(rect, place, a, b, pivot);
                    if (moveToAnchor_) {
                        rect.Position = {0.0f, 0.0f};
                        if (x == 3) rect.Size.x = 0.0f;
                        if (y == 3) rect.Size.y = 0.0f;
                    }
                    changed = true;
                }
                ImGui::PopID();
            }
            if (y == 2) ImGui::Dummy({0, ui::Em(0.2f)});
        }
        ImGui::EndPopup();
    }

    // Held at a point: a position and a length. Stretched: how far from each side.
    for (int i = 0; i < 2; ++i) {
        const bool  wide     = max[i] > min[i];
        float&      position = i ? rect.Position.y : rect.Position.x;
        float&      size     = i ? rect.Size.y : rect.Size.x;
        const float pivot    = i ? rect.Pivot.y : rect.Pivot.x;
        ImGui::PushID(i);
        if (wide) {
            float low = position - pivot * size + 0.0f, high = 0.0f - low - size;
            row(i ? "Top" : "Left");
            bool now = ImGui::DragFloat("##low", &low, 1.0f, 0, 0, "%.1f");
            row(i ? "Bottom" : "Right");
            now |= ImGui::DragFloat("##high", &high, 1.0f, 0, 0, "%.1f");
            if (now) size = -(low + high), position = low + pivot * size, changed = true;
        } else {
            row(i ? "Y" : "X");
            changed |= ImGui::DragFloat("##at", &position, 1.0f, 0, 0, "%.1f");
            row(i ? "Height" : "Width");
            changed |= ImGui::DragFloat("##size", &size, 1.0f, 0, 100000, "%.1f",
                                        ImGuiSliderFlags_AlwaysClamp);
        }
        ImGui::PopID();
    }
    row("Pivot");
    ImGui::PushID("pivot");
    glm::vec2 pivot(rect.Pivot);
    if (DrawVector(&pivot.x, 2, 0.005f)) {
        if (placed) {
            SetAnchors(rect, place, min, max, pivot);
        } else {
            rect.Pivot = se::Vector2(pivot);
        }
        changed = true;
    }
    ImGui::PopID();
    row("Rotation");
    changed |= ImGui::DragFloat("##rotation", &rect.Rotation, 0.5f, 0, 0, "%.1f");
    row("Scale");
    ImGui::PushID("scale");
    changed |= DrawVector(&rect.Scale.x, 2, 0.01f);
    ImGui::PopID();
    row("Opacity");
    changed |=
        ImGui::SliderFloat("##opacity", &rect.Opacity, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    row("Visible");
    changed |= ImGui::Checkbox("##visible", &rect.Visible);
    row("Anchor min");
    ImGui::PushID("min");
    glm::vec2 a = min, b = max;
    bool      moved = DrawVector(&a.x, 2, 0.005f);
    ImGui::PopID();
    row("Anchor max");
    ImGui::PushID("max");
    moved |= DrawVector(&b.x, 2, 0.005f);
    ImGui::PopID();
    if (moved) {
        a = glm::clamp(a, 0.0f, 1.0f), b = glm::clamp(b, a, glm::vec2(1.0f));
        if (placed) {
            SetAnchors(rect, place, a, b, glm::vec2(rect.Pivot));
        } else {
            rect.AnchorMin = se::Vector2(a), rect.AnchorMax = se::Vector2(b);
        }
        changed = true;
    }
    ImGui::EndTable();
    return changed;
}

void InspectorPanel::AddComponentMenu(Editor& editor, se::Entity entity) {
    const float width = ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Add component", {width, ui::Em(2.0f)})) {
        search_.clear();
        ImGui::OpenPopup("add");
    }
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, ui::Em(26)});
    if (!ImGui::BeginPopup("add")) return;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ui::SearchBox("##search", search_, "Search", -1);

    std::map<std::string, std::vector<const se::ComponentType*>> groups;
    const auto                                                   lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                                                                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    for (const auto& type : se::ComponentRegistry::Get().All()) {
        const bool found =
            lower(type->name).find(lower(search_)) != std::string::npos ||
            lower(ui::Readable(type->name)).find(lower(search_)) != std::string::npos;
        if (found && !type->get(entity)) groups[type->category].push_back(type.get());
    }
    if (groups.empty()) ImGui::TextDisabled("Nothing found");
    const se::ComponentType* chosen = nullptr;
    for (const auto& [group, types] : groups) {
        ImGui::SeparatorText(group.c_str());
        for (const auto* type : types)
            if (ImGui::MenuItem(ui::Readable(type->name).c_str())) chosen = type;
    }
    if (!chosen && !groups.empty() && !search_.empty() && ImGui::IsKeyPressed(ImGuiKey_Enter))
        chosen = groups.begin()->second.front();
    if (chosen) {
        void* made = chosen->add(entity, {});
        if (chosen->changed) chosen->changed(entity, made);
        editor.document.Touch();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void InspectorPanel::Draw(Editor& editor) {
    if (!ImGui::Begin("Inspector")) {
        ImGui::End();
        return;
    }
    const se::Entity entity = editor.document.Selected();
    if (!entity.IsValid()) {
        // A file chosen in the Content Browser, until an entity is selected.
        std::error_code ec;
        if (!editor.asset.empty() && fs::exists(editor.asset, ec)) {
            asset_.Draw(editor, editor.asset);
        } else {
            asset_.Close();
            ImGui::TextDisabled("Select an entity to see its components, or a file.");
        }
        ImGui::End();
        return;
    }
    editor.asset.clear();
    asset_.Close();
    ImGui::PushID(static_cast<int>(entt::to_integral(entity.GetHandle())));

    auto&        name = const_cast<se::Entity&>(entity).GetComponent<se::NameComponent>().Name;
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    ui::DrawIcon(ImGui::GetWindowDrawList(), IconOf(entity),
                 {at.x + ui::Em(0.7f), at.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(1.2f),
                 ImGui::GetColorU32(se::theme::Accent));
    ImGui::Dummy({ui::Em(1.5f), ImGui::GetFrameHeight()});
    ImGui::SameLine(0, ui::Em(0.3f));
    ImGui::SetNextItemWidth(-1);
    if (ui::TextField("##name", name)) editor.document.Touch();
    ImGui::Dummy({0, ui::Em(0.15f)});

    // (Names first: a component's change may add another one.)
    std::vector<std::string> names;
    for (const auto& type : se::ComponentRegistry::Get().All())
        if (type->get(entity) && (type->name != "Transform" || !IsUI(entity)))
            names.push_back(type->name);
    for (const auto& one : names) {
        const auto* type = se::ComponentRegistry::Get().Find(one);
        if (void* component = type ? type->get(entity) : nullptr)
            Component(editor, entity, *type, component);
    }
    if (entity.HasComponent<se::UnknownComponents>()) {
        for (const auto& unknown :
             const_cast<se::Entity&>(entity).GetComponent<se::UnknownComponents>().list) {
            ImGui::PushStyleColor(ImGuiCol_Text, se::theme::Warning);
            ImGui::TextWrapped("%s: its code is not loaded. The values are kept.",
                               ui::Readable(unknown.name).c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Dummy({0, ui::Em(0.2f)});
    }
    AddComponentMenu(editor, entity);
    ImGui::PopID();
    ImGui::End();
}

}  // namespace mst
