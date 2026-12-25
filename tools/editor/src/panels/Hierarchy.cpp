#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

#include "../InterfaceTools.h"
#include "Panels.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ui/ImGuiTheme.h"

namespace mst {

namespace {

bool Contains(const std::string& text, const std::string& part) {
    return std::search(text.begin(), text.end(), part.begin(), part.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) ==
                      std::tolower(static_cast<unsigned char>(b));
           }) != text.end();
}

// The keyboard has just moved onto the last item.
bool ReachedByKey() {
    return ImGui::GetItemID() != 0 && GImGui->NavJustMovedToId == ImGui::GetItemID();
}

bool IsUnder(se::Entity entity, se::Entity above) {
    for (se::Entity e = entity; e.IsValid(); e = e.GetParent())
        if (e == above) return true;
    return false;
}

bool AcceptEntity(Editor& editor, se::Entity parent) {
    if (!ImGui::BeginDragDropTarget()) return false;
    bool         moved = false;
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const auto*  payload =
        ImGui::AcceptDragDropPayload(kDragEntity, ImGuiDragDropFlags_AcceptBeforeDelivery |
                                                      ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    if (payload) {
        // Near the edge of a line: before or after that entity, not in it.
        const se::Entity over = parent;
        int              side = 0;
        const float      part = (ImGui::GetMousePos().y - low.y) / std::max(1.0f, high.y - low.y);
        if (over.IsValid()) side = part < 0.28f ? -1 : part > 0.72f ? 1 : 0;
        const ImU32 color = ImGui::GetColorU32(se::theme::Accent);
        if (side) {
            const float y = side < 0 ? low.y : high.y;
            ImGui::GetWindowDrawList()->AddLine({low.x, y}, {high.x, y}, color, 2.0f);
        } else {
            ImGui::GetWindowDrawList()->AddRect(low, high, color);
        }
        if (side) parent = over.GetParent();
        const se::Entity dragged(*static_cast<const entt::entity*>(payload->Data),
                                 &editor.document.Scene());
        const bool allowed = dragged != over && (!parent.IsValid() || !IsUnder(parent, dragged));
        if (payload->IsDelivery() && allowed) {
            int index = -1;
            if (side) {
                index = static_cast<int>(over.GetSiblingIndex()) + (side > 0);
                if (dragged.GetParent().GetHandle() == parent.GetHandle() &&
                    dragged.GetSiblingIndex() < over.GetSiblingIndex())
                    --index;
            }
            Reparent(editor.document.Scene(), editor.uiScreen, dragged, parent, index);
            editor.document.Touch();
            moved = true;
        }
    }
    ImGui::EndDragDropTarget();
    return moved;
}

}  // namespace

void HierarchyPanel::List(se::Entity entity, int depth) {
    const auto children = entity.GetChildren();
    lines_.push_back({entity, depth, !children.empty()});
    if (closed_.contains(entity.GetHandle())) return;
    for (se::Entity child : children) List(child, depth + 1);
}

void HierarchyPanel::Row(Editor& editor, const Line& line) {
    se::Entity        entity = line.entity;
    const std::string name   = entity.GetComponent<se::NameComponent>().Name;
    const bool        chosen = editor.document.Selected() == entity;

    ImGui::PushID(static_cast<int>(entt::to_integral(entity.GetHandle())));
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const float indent = ui::Em(0.4f) + ImGui::GetStyle().IndentSpacing * line.depth;
    ImGui::Indent(indent);

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_OpenOnDoubleClick |
                               ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_FramePadding |
                               ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (!line.parent) flags |= ImGuiTreeNodeFlags_Leaf;
    if (chosen) flags |= ImGuiTreeNodeFlags_Selected;
    const bool typing = renaming_ == entity.GetHandle();
    if (chosen) ImGui::PushStyleColor(ImGuiCol_Header, se::theme::Selection);
    if (typing) flags |= ImGuiTreeNodeFlags_AllowOverlap;
    ImGui::SetNextItemOpen(!closed_.contains(entity.GetHandle()));
    const bool open = ImGui::TreeNodeEx("##row", flags);
    if (ImGui::IsItemToggledOpen()) {
        if (open) {
            closed_.erase(entity.GetHandle());
        } else {
            closed_.insert(entity.GetHandle());
        }
    }
    if (chosen) ImGui::PopStyleColor();

    if ((ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) ||
        ReachedByKey())
        editor.document.Select(entity);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) editor.document.Select(entity);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsItemToggledOpen())
        editor.focusSelected = true;
    if (ImGui::BeginDragDropSource()) {
        const entt::entity handle = entity.GetHandle();
        ImGui::SetDragDropPayload(kDragEntity, &handle, sizeof(handle));
        ImGui::TextUnformatted(name.c_str());
        ImGui::EndDragDropSource();
    }
    AcceptEntity(editor, entity);
    if (ImGui::BeginPopupContextItem("##menu")) {
        if (ImGui::MenuItem("Focus", "F")) editor.focusSelected = true;
        if (!IsUI(entity) && ImGui::MenuItem("Move to the view", "Ctrl+Shift+F"))
            editor.moveToView = true;
        if (entity.HasComponent<se::CameraComponent>() &&
            ImGui::MenuItem("Look through it", nullptr, editor.throughCamera))
            editor.throughCamera = !editor.throughCamera;
        if (ImGui::MenuItem("Rename", "F2")) editor.renameSelected = true;
        if (ImGui::MenuItem("Duplicate", "Ctrl+D"))
            editor.next = [&editor, entity] {
                editor.document.Select(editor.document.Duplicate(entity));
            };
        ImGui::Separator();
        if (IsUI(entity) && ImGui::BeginMenu("Create UI child")) {
            CreateUIMenu(editor);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Create child")) {
            editor.next = [&editor, entity] {
                auto child = editor.Create("Empty");
                child.SetParent(entity);
                child.GetComponent<se::TransformComponent>().SetPosition({0, 0, 0});
            };
        }
        if (ImGui::MenuItem("Unparent", nullptr, false, entity.HasParent()))
            Reparent(editor.document.Scene(), editor.uiScreen, entity, {}), editor.document.Touch();
        ImGui::Separator();
        if (ImGui::MenuItem("Delete", "Del"))
            editor.next = [&editor, entity] { editor.Delete(entity); };
        ImGui::EndPopup();
    }

    ImGui::SameLine(0, ui::Em(0.2f));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ui::DrawIcon(ImGui::GetWindowDrawList(), IconOf(entity),
                 {at.x + ui::Em(0.5f), at.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(),
                 ImGui::GetColorU32(chosen ? se::theme::Accent : se::theme::TextMuted));
    ImGui::Dummy({ui::Em(), ImGui::GetFrameHeight()});
    ImGui::SameLine(0, ui::Em(0.45f));
    if (typing) {
        if (focusName_) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ui::InputText("##name", newName_, nullptr, ImGuiInputTextFlags_AutoSelectAll);
        if (!focusName_ && ImGui::IsItemDeactivated()) {
            if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && !newName_.empty() && newName_ != name) {
                entity.GetComponent<se::NameComponent>().Name = newName_;
                editor.document.Touch();
            }
            renaming_ = entt::null;
        }
        focusName_ = false;
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name.c_str());
        if (entity == camera_) {
            ImGui::SameLine(0, ui::Em(0.6f));
            ImGui::TextColored(se::theme::Accent, "Game camera");
        }
    }

    ImGui::Unindent(indent);
    ImGui::PopID();
}

void HierarchyPanel::Found(Editor& editor, se::Entity entity) {
    const std::string& name = entity.GetComponent<se::NameComponent>().Name;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushID(static_cast<int>(entt::to_integral(entity.GetHandle())));
    const ImVec2 row = ImGui::GetCursorScreenPos();
    if (ImGui::Selectable("##found", editor.document.Selected() == entity,
                          ImGuiSelectableFlags_None, {0, ImGui::GetFrameHeight()}) ||
        ReachedByKey())
        editor.document.Select(entity);
    ui::DrawIcon(ImGui::GetWindowDrawList(), IconOf(entity),
                 {row.x + ui::Em(0.8f), row.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(),
                 ImGui::GetColorU32(se::theme::TextMuted));
    ImGui::GetWindowDrawList()->AddText({row.x + ui::Em(1.7f), row.y + ui::Em(0.2f)},
                                        ImGui::GetColorU32(se::theme::Text), name.c_str());
    ImGui::PopID();
}

void HierarchyPanel::Draw(Editor& editor) {
    if (!ImGui::Begin("Hierarchy")) {
        ImGui::End();
        return;
    }
    auto& scene = editor.document.Scene();
    if (editor.renameSelected) {
        if (const auto entity = editor.document.Selected(); entity.IsValid()) {
            renaming_  = entity.GetHandle();
            newName_   = entity.GetComponent<se::NameComponent>().Name;
            focusName_ = true;
        }
        editor.renameSelected = false;
    }

    ui::SearchBox(
        "##search", search_, "Search",
        ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 1.15f - ui::Em(0.4f));
    ui::Space(0.4f);
    if (ui::IconButton("##create", ui::Icon::Plus, "Create an entity")) ImGui::OpenPopup("create");
    if (ImGui::BeginPopup("create")) {
        CreateMenu(editor);
        ImGui::EndPopup();
    }

    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    // Lines of whole pixels: the clipper takes every line to be as high as the first.
    const float space = (std::round(ui::Em(1.4f)) - ui::Em()) * 0.5f;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::Em(0.3f), space));
    if (ImGui::BeginTable("tree", 1, ImGuiTableFlags_ScrollY)) {
        // The scene itself: drop on it to take an entity out of its parent.
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Selectable("##scene", false, ImGuiSelectableFlags_None,
                          {0, ImGui::GetFrameHeight()});
        if (ImGui::IsItemClicked() || ReachedByKey()) editor.document.Select({});
        AcceptEntity(editor, {});
        ui::DrawIcon(ImGui::GetWindowDrawList(), ui::Icon::Scene,
                     {at.x + ui::Em(0.8f), at.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(),
                     ImGui::GetColorU32(se::theme::Accent));
        const std::string title = editor.document.Name();
        ImGui::GetWindowDrawList()->AddText({at.x + ui::Em(1.7f), at.y + ui::Em(0.2f)},
                                            ImGui::GetColorU32(se::theme::Text), title.c_str());

        // Something selected elsewhere, as in the viewport: its parents open to show it.
        const se::Entity selected = editor.document.Selected();
        if (!selected.IsValid()) {
            shown_ = entt::null;
        } else if (shown_ != selected.GetHandle()) {
            for (se::Entity e = selected.GetParent(); e.IsValid(); e = e.GetParent())
                closed_.erase(e.GetHandle());
        }
        camera_ = scene.GetCameraEntity();
        lines_.clear();
        for (se::Entity entity : se::SceneFile::InOrder(scene)) {
            if (search_.empty()) {
                if (!entity.HasParent()) List(entity, 0);
            } else if (Contains(entity.GetComponent<se::NameComponent>().Name, search_)) {
                lines_.push_back({entity});
            }
        }
        // Only the lines in view are drawn, and the one being renamed.
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lines_.size()));
        int reveal = -1;
        for (size_t i = 0; i < lines_.size(); ++i) {
            const entt::entity handle = lines_[i].entity.GetHandle();
            if (handle == renaming_) clipper.IncludeItemByIndex(static_cast<int>(i));
            if (lines_[i].entity == selected && handle != shown_) reveal = static_cast<int>(i);
        }
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                if (search_.empty()) {
                    Row(editor, lines_[i]);
                } else {
                    Found(editor, lines_[i].entity);
                }
            }
        }
        if (reveal >= 0) {
            shown_             = selected.GetHandle();
            const float height = clipper.ItemsHeight, view = ImGui::GetWindowHeight();
            const float y = height * static_cast<float>(reveal + 1);  // (after the scene's line)
            if (y < ImGui::GetScrollY() || y + height > ImGui::GetScrollY() + view)
                ImGui::SetScrollY(std::max(0.0f, y - view * 0.5f));
        }
        // The empty space below.
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const float rest = std::max(ImGui::GetContentRegionAvail().y, ui::Em(2));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);  // (the arrows stop at the last entity)
        if (ImGui::InvisibleButton("##rest",
                                   {std::max(1.0f, ImGui::GetContentRegionAvail().x), rest}))
            editor.document.Select({});
        ImGui::PopItemFlag();
        AcceptEntity(editor, {});
        if (ImGui::BeginPopupContextItem("##restmenu")) {
            CreateMenu(editor);
            ImGui::EndPopup();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar(3);
    ImGui::End();
}

const std::vector<EntityKind>& KindsOfEntity() {
    static const std::vector<EntityKind> kinds = {
        {"Empty", ui::Icon::Empty, "", ""},
        {"Cube", ui::Icon::Cube, "MeshRenderer", "Cube"},
        {"Sphere", ui::Icon::Cube, "MeshRenderer", "Sphere"},
        {"Capsule", ui::Icon::Cube, "MeshRenderer", "Capsule"},
        {"Cylinder", ui::Icon::Cube, "MeshRenderer", "Cylinder"},
        {"Plane", ui::Icon::Cube, "MeshRenderer", "Plane"},
        {"Directional Light", ui::Icon::Light, "DirectionalLight", ""},
        {"Sky", ui::Icon::Globe, "Sky", ""},
        {"Camera", ui::Icon::Camera, "Camera", ""},
        {"Character", ui::Icon::Person, "Character", ""},
    };
    return kinds;
}

void CreateMenu(Editor& editor) {
    std::string component;  // of the entry before: a line between two sorts
    for (const EntityKind& kind : KindsOfEntity()) {
        if (kind.component != component && component != "DirectionalLight" && component != "Sky" &&
            component != "Camera")
            ImGui::Separator();
        component       = kind.component;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::MenuItem((std::string("      ") + kind.name).c_str()))
            editor.next = [&editor, kind] { editor.Create(kind.name, kind.component, kind.mesh); };
        ui::DrawIcon(ImGui::GetWindowDrawList(), kind.icon,
                     {at.x + ui::Em(0.6f), at.y + ui::Em(0.5f)}, ui::Em(),
                     ImGui::GetColorU32(se::theme::TextMuted));
        if (component.empty() && ImGui::BeginMenu("      UI")) {
            CreateUIMenu(editor);
            ImGui::EndMenu();
        }
    }
}

}  // namespace mst
