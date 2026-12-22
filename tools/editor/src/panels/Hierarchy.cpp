#include <algorithm>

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

bool IsUnder(se::Entity entity, se::Entity above) {
    for (se::Entity e = entity; e.IsValid(); e = e.GetParent())
        if (e == above) return true;
    return false;
}

// Keeps the entity where it is in the world.
void Reparent(se::Entity entity, se::Entity parent) {
    const glm::mat4 world = entity.ComputeWorldMatrix();
    entity.SetParent(parent);
    PlaceInWorld(entity, world, true, true, true);
}

bool AcceptEntity(Editor& editor, se::Entity parent) {
    if (!ImGui::BeginDragDropTarget()) return false;
    bool        moved   = false;
    const auto* payload = ImGui::AcceptDragDropPayload(kDragEntity);
    if (payload) {
        const se::Entity dragged(*static_cast<const entt::entity*>(payload->Data),
                                 &editor.document.Scene());
        if (!parent.IsValid() || !IsUnder(parent, dragged)) {
            Reparent(dragged, parent);
            editor.document.Touch();
            moved = true;
        }
    }
    ImGui::EndDragDropTarget();
    return moved;
}

}  // namespace

void HierarchyPanel::Row(Editor& editor, se::Entity entity) {
    const auto        children = entity.GetChildren();
    const std::string name     = entity.GetComponent<se::NameComponent>().Name;
    const bool        chosen   = editor.document.Selected() == entity;

    ImGui::PushID(static_cast<int>(entt::to_integral(entity.GetHandle())));
    ImGui::TableNextRow();
    ImGui::TableNextColumn();

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_OpenOnDoubleClick |
                               ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_DefaultOpen |
                               ImGuiTreeNodeFlags_FramePadding;
    if (children.empty()) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (chosen) flags |= ImGuiTreeNodeFlags_Selected;
    const bool typing = renaming_ == entity.GetHandle();
    if (chosen) ImGui::PushStyleColor(ImGuiCol_Header, se::theme::Selection);
    if (typing) flags |= ImGuiTreeNodeFlags_AllowOverlap;
    const bool open = ImGui::TreeNodeEx("##row", flags);
    if (chosen) ImGui::PopStyleColor();

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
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
        if (ImGui::MenuItem("Rename", "F2")) editor.renameSelected = true;
        if (ImGui::MenuItem("Duplicate", "Ctrl+D"))
            editor.next = [&editor, entity] {
                editor.document.Select(editor.document.Duplicate(entity));
            };
        ImGui::Separator();
        if (ImGui::MenuItem("Create child")) {
            editor.next = [&editor, entity] {
                auto child = editor.Create("Empty");
                child.SetParent(entity);
                child.GetComponent<se::TransformComponent>().SetPosition({0, 0, 0});
            };
        }
        if (ImGui::MenuItem("Unparent", nullptr, false, entity.HasParent()))
            Reparent(entity, {}), editor.document.Touch();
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
    }

    if (open && !children.empty()) {
        for (se::Entity child : children) Row(editor, child);
        ImGui::TreePop();
    }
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
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::Em(0.3f), ui::Em(0.2f)));
    if (ImGui::BeginTable("tree", 1, ImGuiTableFlags_ScrollY)) {
        // The scene itself: drop on it to take an entity out of its parent.
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Selectable("##scene", false, ImGuiSelectableFlags_None,
                          {0, ImGui::GetFrameHeight()});
        if (ImGui::IsItemClicked()) editor.document.Select({});
        AcceptEntity(editor, {});
        ui::DrawIcon(ImGui::GetWindowDrawList(), ui::Icon::Scene,
                     {at.x + ui::Em(0.8f), at.y + ImGui::GetFrameHeight() * 0.5f}, ui::Em(),
                     ImGui::GetColorU32(se::theme::Accent));
        const std::string title = editor.document.Name();
        ImGui::GetWindowDrawList()->AddText({at.x + ui::Em(1.7f), at.y + ui::Em(0.2f)},
                                            ImGui::GetColorU32(se::theme::Text), title.c_str());

        const auto all = se::SceneFile::InOrder(scene);
        if (search_.empty()) {
            ImGui::Indent(ui::Em(0.4f));
            for (se::Entity entity : all)
                if (!entity.HasParent()) Row(editor, entity);
            ImGui::Unindent(ui::Em(0.4f));
        } else {
            for (se::Entity entity : all) {
                const std::string& name = entity.GetComponent<se::NameComponent>().Name;
                if (!Contains(name, search_)) continue;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(entt::to_integral(entity.GetHandle())));
                const ImVec2 row    = ImGui::GetCursorScreenPos();
                const bool   chosen = editor.document.Selected() == entity;
                if (ImGui::Selectable("##found", chosen, ImGuiSelectableFlags_None,
                                      {0, ImGui::GetFrameHeight()}))
                    editor.document.Select(entity);
                ui::DrawIcon(ImGui::GetWindowDrawList(), IconOf(entity),
                             {row.x + ui::Em(0.8f), row.y + ImGui::GetFrameHeight() * 0.5f},
                             ui::Em(), ImGui::GetColorU32(se::theme::TextMuted));
                ImGui::GetWindowDrawList()->AddText({row.x + ui::Em(1.7f), row.y + ui::Em(0.2f)},
                                                    ImGui::GetColorU32(se::theme::Text),
                                                    name.c_str());
                ImGui::PopID();
            }
        }
        // The empty space below.
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const float rest = std::max(ImGui::GetContentRegionAvail().y, ui::Em(2));
        if (ImGui::InvisibleButton("##rest",
                                   {std::max(1.0f, ImGui::GetContentRegionAvail().x), rest}))
            editor.document.Select({});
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

void CreateMenu(Editor& editor) {
    const auto item = [&](const char* label, ui::Icon icon, const char* component,
                          const char* mesh = "") {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::MenuItem((std::string("      ") + label).c_str()))
            editor.next = [&editor, label = std::string(label), component = std::string(component),
                           mesh = std::string(mesh)] { editor.Create(label, component, mesh); };
        ui::DrawIcon(ImGui::GetWindowDrawList(), icon, {at.x + ui::Em(0.6f), at.y + ui::Em(0.5f)},
                     ui::Em(), ImGui::GetColorU32(se::theme::TextMuted));
    };
    item("Empty", ui::Icon::Empty, "");
    ImGui::Separator();
    item("Cube", ui::Icon::Cube, "MeshRenderer", "Cube");
    item("Sphere", ui::Icon::Cube, "MeshRenderer", "Sphere");
    item("Capsule", ui::Icon::Cube, "MeshRenderer", "Capsule");
    item("Cylinder", ui::Icon::Cube, "MeshRenderer", "Cylinder");
    item("Plane", ui::Icon::Cube, "MeshRenderer", "Plane");
    ImGui::Separator();
    item("Directional Light", ui::Icon::Light, "DirectionalLight");
    item("Sky", ui::Icon::Globe, "Sky");
    item("Camera", ui::Icon::Camera, "Camera");
    item("Character", ui::Icon::Person, "Character");
}

}  // namespace mst
