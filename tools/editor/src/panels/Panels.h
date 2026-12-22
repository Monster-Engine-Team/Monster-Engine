#pragma once
/**
 * Panels.h - the editor's windows. Each draws itself once a frame.
 */
#include <chrono>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "../Editor.h"
#include "viewport/EditorCamera.h"
#include "viewport/EditorFramebuffer.h"
#include "viewport/EditorGrid.h"

namespace mst {

class HierarchyPanel {
   public:
    void Draw(Editor& editor);

   private:
    struct Line {
        se::Entity entity;
        int        depth  = 0;
        bool       parent = false;
    };
    void List(se::Entity entity, int depth);
    void Row(Editor& editor, const Line& line);
    void Found(Editor& editor, se::Entity entity);

    std::vector<Line>                lines_;               // what the open entities show
    std::unordered_set<entt::entity> closed_;              // their children are hidden
    entt::entity                     shown_ = entt::null;  // the selection it last scrolled to

    std::string  search_;
    entt::entity renaming_ = entt::null;
    std::string  newName_;
    bool         focusName_ = false;
};

class InspectorPanel {
   public:
    void Draw(Editor& editor);

   private:
    void Component(Editor& editor, se::Entity entity, const se::ComponentType& type,
                   void* component);
    void AddComponentMenu(Editor& editor, se::Entity entity);

    std::string search_;
    std::string copiedType_, copied_;  // one component's values
};

class ViewportPanel {
   public:
    void Render(Editor& editor);  // the scene into a texture; before ImGui's frame
    void Draw(Editor& editor);
    void SavePicture(
        const std::filesystem::path& file) const;  // what it shows, as the project's picture

    bool Focused() const {
        return focused_;
    }

   private:
    void Controls(Editor& editor);
    void MoveCamera(Editor& editor);
    void Shapes(Editor& editor);
    void Gizmo(Editor& editor);
    void Pick(Editor& editor);
    void DropTarget(Editor& editor);

    bool        ToScreen(const glm::vec3& world, ImVec2& out) const;
    void        Line(const glm::vec3& a, const glm::vec3& b, ImU32 color, float width) const;
    void        Box(const glm::mat4& world, const glm::vec3& min, const glm::vec3& max, ImU32 color,
                    float width) const;
    se::Vector3 RayThrough(ImVec2 screen) const;
    se::Vector3 GroundUnder(ImVec2 screen) const;

    std::unique_ptr<EditorFramebuffer> target_;
    std::unique_ptr<EditorGrid>        grid_;
    EditorCamera                       camera_;
    glm::mat4                          view_{1.0f}, projection_{1.0f};
    ImVec2                             at_{0, 0}, size_{1280, 720};
    bool                               focused_ = false, hovered_ = false, looking_ = false;
    bool                               showGrid_ = true, showColliders_ = true, showIcons_ = true;
    float                              speed_    = 1.0f;
    bool                               noCamera_ = false;
};

class ContentPanel {
   public:
    void Draw(Editor& editor);

   private:
    struct Item {
        std::filesystem::path path;
        std::string           name;
        bool                  folder = false;
    };
    void Tree(const std::filesystem::path& folder);
    void Go(const std::filesystem::path& folder);
    void Read();
    void Tile(Editor& editor, const Item& item, float width);
    void Open(Editor& editor, const Item& item);
    void Import();
    void Popups();
    void Ask(const char* popup, const std::filesystem::path& path);

    std::filesystem::path                 folder_ = "assets";
    std::vector<Item>                     items_;
    std::chrono::steady_clock::time_point readAt_{};
    std::string                           search_, newName_;
    std::filesystem::path                 selected_;
    std::filesystem::path                 target_;  // of a popup
    const char*                           popup_  = nullptr;
    bool                                  reveal_ = false;  // the tree opens down to the folder
};

class ConsolePanel {
   public:
    ConsolePanel();
    ~ConsolePanel();
    void Draw();

   private:
    struct Row {
        int         level = 0;  // 0 info, 1 warning, 2 error
        std::string time, text;
    };
    void Run(const std::string& command);

    // Written by the log from any thread.
    struct Incoming {
        std::mutex       lock;
        std::vector<Row> rows;
    };
    std::shared_ptr<Incoming> incoming_ = std::make_shared<Incoming>();
    std::shared_ptr<void>     sink_;
    std::deque<Row>           rows_;
    int                       count_[3] = {};
    bool                      show_[3]  = {true, true, true};
    std::string               filter_, command_;
};

}  // namespace mst
