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
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../Editor.h"
#include "AssetView.h"
#include "engine/ui/scene/SceneUI.h"
#include "engine/ui/scene/UIComponents.h"
#include "viewport/EditorCamera.h"
#include "viewport/EditorFramebuffer.h"
#include "viewport/EditorGrid.h"

namespace mst {

// A path of the project, with a button to choose one and room to drop one: true when it changed.
// `extensions`: ".png .jpg".
bool FileField(Editor& editor, const std::string& extensions, std::string& value);
bool HasExtension(const std::string& list, const std::filesystem::path& file);

// The sizes of screen to choose from, in a menu: true when `size` changed. `free`: also none, 0 x 0.
bool ScreenMenu(se::Vector2& size, bool free);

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
    se::Entity                       camera_;              // the one the game looks through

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
    bool Rect(Editor& editor, se::Entity entity);  // a RectTransform, by its anchors

    std::string search_;
    std::string copiedType_, copied_;  // one component's values
    bool        moveToAnchor_ = true;
    AssetView   asset_;
};

class ViewportPanel {
   public:
    void Render(Editor& editor);  // the scene into a texture; before ImGui's frame
    void Draw(Editor& editor);
    void SavePicture(
        const std::filesystem::path& file) const;  // what it shows, as the project's picture

    // What it shows: RGBA, the bottom row first.
    bool Pixels(std::vector<uint8_t>& rgba, int& width, int& height) const;
    void Look(const se::Vector3& from, const se::Vector3& at) {
        camera_.Look(from, at);
    }

    bool Focused() const {
        return focused_;
    }

   private:
    void Controls(Editor& editor);
    void DebugMenu(Editor& editor, float right);  // its button, ending at `right`
    void DebugLegend(const Editor& editor) const;
    void OverdrawBar() const;
    void CameraMenu(Editor& editor);
    void MoveCamera(Editor& editor);
    // The one looked through instead of the editor's: the selected camera, else the game's.
    se::Entity Through(Editor& editor) const;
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
    Camera                             lens_;  // while looking through a camera of the scene
    glm::mat4                          view_{1.0f}, projection_{1.0f};
    ImVec2                             at_{0, 0}, size_{1280, 720};     // the picture
    ImVec2                             roomAt_{0, 0}, room_{1280, 720};  // the panel
    bool                               focused_ = false, hovered_ = false;
    bool                               looking_ = false, panning_ = false;  // a drag, begun here
    bool                               showGrid_ = true, showColliders_ = true, showIcons_ = true;
    bool                               showUI_   = false;
    float                              speed_    = 1.0f;
    bool                               noCamera_ = false;
};

// The game's interface, as on a screen of a size one chooses, to be laid out with the mouse.
class InterfacePanel {
   public:
    static constexpr const char* kTitle = "UI";

    void Render(Editor& editor);  // before ImGui's frame
    void Draw(Editor& editor);
    // The whole screen at its own size: RGBA, the bottom row first.
    bool SavePicture(Editor& editor, std::vector<uint8_t>& rgba, int& width, int& height) const;

   private:
    enum class Drag { None, Move, Size, Turn };
    void      Controls(Editor& editor);
    void      Edit(Editor& editor, const std::vector<se::UINode>& nodes);
    void      Drop(Editor& editor, const std::vector<se::UINode>& nodes);
    void      Fit(const glm::vec2& screen);
    glm::vec2 Snapped(const std::vector<se::UINode>& nodes, int index, const glm::vec2& low,
                      const glm::vec2& high, const glm::vec2& use);

    std::unique_ptr<EditorFramebuffer> target_;
    ImVec2                             at_{0, 0};
    glm::vec2                          room_{0.0f}, pan_{0.0f};
    float                              zoom_  = 0.5f;
    bool                               shown_ = false, focused_ = false, hovered_ = false;
    bool                               fit_ = true, snap_ = true, panning_ = false;

    Drag                                         drag_ = Drag::None;
    glm::vec2                                    grip_{0.0f}, from_{0.0f};
    se::UIRectComponent                          start_;
    bool                                         moved_ = false, again_ = false;
    std::vector<std::pair<glm::vec2, glm::vec2>> guides_;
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
    // What a folder holds, read again when it changes.
    struct Folder {
        std::filesystem::file_time_type       time{};
        std::chrono::steady_clock::time_point looked{};
        std::vector<std::filesystem::path>    folders, shown;  // shown: a few files with a picture
        size_t                                count = 0;
    };
    const Folder& In(const std::filesystem::path& folder);

    void Tree(const std::filesystem::path& folder);
    void Go(const std::filesystem::path& folder);
    void Step(std::vector<std::filesystem::path>& from, std::vector<std::filesystem::path>& to);
    void Read();
    void Toolbar();
    void Crumbs(float width);
    void Files(Editor& editor);
    void Tile(Editor& editor, const Item& item, ImVec2 size, bool line);
    void Picture(Editor& editor, const Item& item, ImVec2 low, ImVec2 high);
    void Open(Editor& editor, const Item& item);
    void Import();
    void NewFolder();
    void NewGraph();
    void Popups(Editor& editor);
    void Ask(const char* popup, const std::filesystem::path& path);

    std::filesystem::path                   folder_ = "assets";
    std::vector<Item>                       items_;
    std::chrono::steady_clock::time_point   readAt_{};
    std::string                             search_, newName_;
    std::filesystem::path                   selected_;
    std::filesystem::path                   target_;  // of a popup
    std::vector<std::filesystem::path>      back_, forward_;
    std::unordered_map<std::string, Folder> known_;
    float       tile_   = 7.6f;  // the tiles' width, in ems; small: a list
    const char* popup_  = nullptr;
    bool        reveal_ = false;  // the tree opens down to the folder
};

class ConsolePanel {
   public:
    ConsolePanel();
    ~ConsolePanel();
    void Draw();

    struct Row {
        int         level = 0;  // 0 info, 1 warning, 2 error
        std::string time, text;
        uint64_t    number = 0;  // 1 for the first ever
    };
    const std::deque<Row>& Rows();  // up to now
    uint64_t               Last() const {
        return last_;
    }
    void Run(const std::string& command);

   private:
    // Written by the log from any thread.
    struct Incoming {
        std::mutex       lock;
        std::vector<Row> rows;
    };
    std::shared_ptr<Incoming> incoming_ = std::make_shared<Incoming>();
    std::shared_ptr<void>     sink_;
    std::deque<Row>           rows_;
    uint64_t                  last_     = 0;
    int                       count_[3] = {};
    bool                      show_[3]  = {true, true, true};
    std::string               filter_, command_;
};

}  // namespace mst
