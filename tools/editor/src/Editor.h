#pragma once
/**
 * Editor.h - what the panels share.
 */
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

#include "DebugViews.h"
#include "Document.h"
#include "Extensions.h"
#include "GameBuild.h"
#include "GameCode.h"
#include "assets/AssetPreviews.h"
#include "ui/Widgets.h"

namespace mst {

enum class Tool { Select, Move, Rotate, Scale };

struct Editor {
    Document   document;
    GameCode   game;
    GameBuild  build;  // (one of the two at a time: both compile the game's code)
    Extensions extensions{*this};
    DebugViews debug;  // what the viewport shows in place of the final picture

    Tool  tool       = Tool::Move;
    bool  worldSpace = true;
    bool  snap       = false;
    float snapMove = 0.5f, snapAngle = 15.0f, snapScale = 0.1f;

    // Set by a panel, carried out by the layer between frames: they replace the scene.
    std::function<void()> next;

    bool focusSelected  = false;  // the viewport moves to the selected entity
    bool moveToView     = false;  // the selected entity goes where the viewport looks from
    bool throughCamera  = false;  // the viewport shows what the game's camera sees
    bool renameSelected = false;  // the hierarchy opens its name for typing
    bool showUI         = false;  // the UI panel comes to the front
    bool filesFocused   = false;  // F2 and Del are for the Content Browser's file

    std::filesystem::path asset;  // what the Inspector shows while no entity is selected
    AssetPreviews         previews;
    std::filesystem::path graph;  // the animation graph in the Animation panel

    se::Vector2 uiScreen{1920.0f, 1080.0f};  // the player's, in the UI panel
    se::Vector2 screen{0.0f, 0.0f};          // the viewport's; 0: as large as the panel

    // Opens a scene, asking about unsaved changes first.
    std::function<void(const std::filesystem::path&)> openScene;
    // Shows an animation graph in its panel, asking about unsaved changes of another first.
    std::function<void(const std::filesystem::path&)> openGraph;
    // Writes the scene to a file of the project, and its picture.
    std::function<bool(const std::filesystem::path&, std::string* error)> saveScene;

    // Compiles the game's code and loads it, unless a build of the game does.
    void Compile() {
        if (build.Running()) return;
        build.Forget();
        game.Compile();
    }

    // Adds an entity where the viewport looks, and selects it.
    se::Entity Create(const std::string& name, const std::string& component = "",
                      const std::string& mesh = "");
    se::Entity CreateFromAsset(const std::filesystem::path& file, const se::Vector3& at);
    void       Delete(se::Entity entity);

    bool        gameHasKeys = false;  // a client holds keys down for the game that plays
    se::Vector3 newEntityAt{0.0f};
    se::Matrix4 view{1.0f};  // where the viewport looks from, in the world: for a new camera
};

// What the Create menu makes, the game's interface aside.
struct EntityKind {
    const char* name;
    ui::Icon    icon;
    const char* component;
    const char* mesh;
};
const std::vector<EntityKind>& KindsOfEntity();

// The entries of the Create menu; carried out by editor.next.
void CreateMenu(Editor& editor);
void CreateUIMenu(Editor& editor);  // the elements of an interface

// Sets the entity's own values so that it is there in the world, whatever its parent.
void PlaceInWorld(se::Entity entity, const glm::mat4& world, bool position, bool rotation,
                  bool scale);

// The icon of an entity in lists.
ui::Icon IconOf(se::Entity entity);

// Names of dragged things: ImGui::SetDragDropPayload.
inline constexpr const char* kDragEntity = "MST_ENTITY";  // entt::entity
inline constexpr const char* kDragAsset  = "MST_ASSET";   // the path, UTF-8, ended by 0

}  // namespace mst
