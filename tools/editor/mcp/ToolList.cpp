#include "ToolList.h"

namespace mst {

const char* const kInstructions =
    R"(Works in the Monster Engine editor: a C++ game engine with scenes made of entities and components.

- Start with editor_status. Without an open editor: list_projects, then open_project (or create_project).
- Entities have ids such as e12.3. An undo, opening a scene, Play and Stop give all of them new ones: call get_scene again. A name that only one entity has also works.
- list_component_types tells which components there are and, with names, their fields. Y is up, units are meters, angles are degrees.
- Changes appear in the editor at once and can be undone. They are in the file only after scene_file save.
- While the game plays, changes go to a running copy and are lost at stop.
- Look at the result with screenshot.
- Game code is C++ in the project's src/. Read engine_docs docs/GameCode.md before writing any. After changing it, compile_game_code compiles it and loads it, or returns the errors. Its components are then in list_component_types.
- A game interface (menus, HUD) is made of entities in a Canvas: create_entities with kind Button, Text, Panel... It is laid out by RectTransform in pixels of the canvas' reference size, y down, by anchors and pivot from 0 (left, top) to 1. A component above a control hears it in OnUIEvent, by the control's action.
- A project extends the editor with SE_GAME_EDITOR in its code; editor_extensions runs what it adds.)";

const std::vector<ToolInfo>& Tools() {
    static const std::vector<ToolInfo> tools = {
        {"editor_status", "Editor status",
         "The open editors, and in the one in use: project, scene, whether it is saved, whether "
         "the "
         "game plays, the selected entity, the state of the game code.",
         "", "", true},
        {"list_projects", "List projects",
         "The projects this user has opened, and the templates for a new one.", "", "", true},
        {"open_project", "Open a project",
         "Uses the editor that has this project open, or starts one. The tools after it work "
         "there.",
         R"("folder": {"type": "string", "description": "The project's folder, with its .mstproj file"})",
         "folder"},
        {"create_project", "Create a project", "Makes a new project from a template and opens it.",
         R"("name": {"type": "string", "description": "A letter, then letters, digits or _"},
            "template": {"type": "string", "description": "One of list_projects; Empty if left out"},
            "location": {"type": "string", "description": "The folder to make it in; the hub's usual one if left out"})",
         "name"},
        {"get_scene", "Read the scene",
         "The entities as a tree, one a line: id, name, components. At most 400 a call.",
         R"("entity": {"type": "string", "description": "Only this one and what is in it"},
            "depth": {"type": "integer", "description": "How many levels of children"},
            "search": {"type": "string", "description": "Only those with this in the name or in a component's name"},
            "offset": {"type": "integer", "description": "Skips so many"})",
         "", true},
        {"get_entities", "Read entities",
         "All the values of the components of some entities. For an element of an interface also "
         "where it is on the screen, in pixels.",
         R"("entities": {"type": "array", "items": {"type": "string"}, "description": "Ids"})",
         "entities", true},
        {"list_component_types", "List component types",
         "The names of all component types, the project's own included. With names: their fields, "
         "types, limits and usual values.",
         R"("names": {"type": "array", "items": {"type": "string"}})", "", true},
        {"create_entities", "Create entities",
         "Adds entities, with components and children, in one step to undo. All or nothing: a "
         "mistake in one makes none. Without kind or asset the entity has only a Transform. "
         "Example: {\"entities\": [{\"kind\": \"Cube\", \"name\": \"Crate\", \"components\": "
         "{\"Transform\": {\"position\": [0, 0.5, 0]}, \"BoxCollider\": {}}}]}",
         R"("entities": {"type": "array", "items": {"$ref": "#/$defs/entity"}},
            "parent": {"type": "string", "description": "Id of the entity to put them in"},
            "select": {"type": "boolean", "description": "Select the last one; true if left out"})",
         "entities"},
        {"update_entities", "Change entities",
         "Writes component values (only the fields given), adds missing components, removes, "
         "renames, moves in the tree. All in one step to undo; a mistake in one changes none.",
         R"("changes": {"type": "array", "items": {"type": "object", "additionalProperties": false, "required": ["entity"], "properties": {
                "entity": {"type": "string"},
                "name": {"type": "string"},
                "parent": {"type": ["string", "null"], "description": "Id of the new parent, null for none. It stays where it is in the world, or on the screen"},
                "index": {"type": "integer", "description": "Its place among its siblings, or among those without a parent, from 0; in an interface the last is drawn on top"},
                "components": {"type": "object", "description": "{\"Transform\": {\"position\": [0, 1, 0]}}", "additionalProperties": {"type": "object"}},
                "remove": {"type": "array", "items": {"type": "string"}, "description": "Names of components"}}}})",
         "changes"},
        {"delete_entities", "Delete entities",
         "Deletes entities and their children. Can be undone.",
         R"("entities": {"type": "array", "items": {"type": "string"}})", "entities"},
        {"duplicate_entity", "Duplicate an entity",
         "Copies an entity with its children, beside it, and selects the copy.",
         R"("entity": {"type": "string"})", "entity"},
        {"select_entity", "Select an entity",
         "Selects it in the editor, for the user to see. Without entity: selects nothing.",
         R"("entity": {"type": "string"},
            "focus": {"type": "boolean", "description": "Also moves the view to it"})"},
        {"scene_file", "Scene file",
         "new, open or save a scene (.mstscene), or make it the one the project starts with.",
         R"("action": {"type": "string", "enum": ["new", "open", "save", "set_start"]},
            "path": {"type": "string", "description": "From the project's folder: assets/scenes/level.mstscene. For save: the open file if left out"},
            "discard": {"type": "boolean", "description": "For new and open: lose the changes that are not saved. Ask the user first"})",
         "action", false, true},
        {"animation_graph", "Animation graph",
         "Opens an .animgraph in the Animation panel, where its figure plays it, sets the values "
         "the "
         "game would set, and tells the state each state machine is in. The file is JSON: "
         "engine_docs docs/systems/Animation.md. Write it with write_file, look with screenshot "
         "of the window.",
         R"("path": {"type": "string", "description": "From the project's folder; the open graph if left out"},
            "values": {"type": "object", "description": "By name: {\"speed\": 2.5, \"jump\": true}"},
            "states_of": {"type": "integer", "description": "The id of a state machine to show the states of; 0 for the graph"},
            "discard": {"type": "boolean", "description": "Lose the changes of the open graph that are not saved. Ask the user first"})"},
        {"undo", "Undo or redo", "Takes back the last changes to the scene, or redoes them.",
         R"("steps": {"type": "integer"}, "redo": {"type": "boolean"})"},
        {"play", "Play",
         "play runs a copy of the scene (or goes on after a pause), stop throws it away, pause "
         "holds "
         "it, step pauses and goes some frames on.",
         R"("action": {"type": "string", "enum": ["play", "stop", "pause", "step"]},
            "frames": {"type": "integer", "description": "For step: how many, of 1/60 s; 3600 at most"},
            "keys": {"type": "array", "items": {"type": "string"}, "description": "For step: keys held down meanwhile, such as W, Space, LeftShift"})",
         "action"},
        {"click_ui", "Click in the game's interface",
         "While the game plays: clicks a button or toggle as the player would.",
         R"("entity": {"type": "string"})", "entity"},
        {"compile_game_code", "Compile the game code",
         "Compiles the project's src/ and loads it in the editor. Waits for the end; returns the "
         "compiler's errors.",
         ""},
        {"build_game", "Build the game",
         "Makes a folder with the game, to run on a computer without the engine: compiles the code "
         "and copies what it needs. The scene must be saved. Waits for the end; returns the "
         "program to run, or the errors.",
         R"("folder": {"type": "string", "description": "From the project's folder; build/<the project's name> if left out. An earlier build in it is replaced"})"},
        {"read_console", "Read the console",
         "The editor's log: messages of the engine, the game and the compiler.",
         R"("level": {"type": "string", "enum": ["info", "warning", "error"], "description": "This and worse"},
            "after": {"type": "integer", "description": "Only what came after this number, from the call before"},
            "contains": {"type": "string"},
            "limit": {"type": "integer", "description": "The last so many; 100 if left out"})",
         "", true},
        {"run_console_command", "Run a console command",
         "Runs a command of the engine's console and returns what it writes; help lists them.",
         R"("command": {"type": "string"})", "command"},
        {"screenshot", "Take a picture",
         "viewport: the 3D scene, or the game while it plays. ui: the game's interface alone, on a "
         "screen of any size. window: the whole editor, with the project's own windows.",
         R"("view": {"type": "string", "enum": ["viewport", "ui", "window"], "description": "viewport if left out"},
            "camera": {"type": "object", "additionalProperties": false, "required": ["position", "target"], "description": "For the viewport: moves the editor's camera first", "properties": {
                "position": {"type": "array", "items": {"type": "number"}},
                "target": {"type": "array", "items": {"type": "number"}}}},
            "screen": {"type": "array", "items": {"type": "number"}, "description": "For ui: [width, height] in pixels"},
            "max_size": {"type": "integer", "description": "Of the longest side; 1024 if left out"})",
         "", true},
        {"editor_extensions", "The project's editor extensions",
         "Lists the windows, menu entries and inspectors that the project's code adds to the "
         "editor; opens a window or runs a menu entry.",
         R"("window": {"type": "string", "description": "Title of one to open"},
            "menu": {"type": "string", "description": "Path of an entry to run: Tools/Count entities"})"},
        {"engine_docs", "The engine's documentation",
         "The pages of the engine's documentation, with examples of game code, and its C++ "
         "headers. "
         "Without arguments: the pages.",
         R"("search": {"type": "string", "description": "Lines with this, in pages and headers"},
            "read": {"type": "string", "description": "docs/GameCode.md, engine/ecs/Component.h..."},
            "from_line": {"type": "integer"}, "lines": {"type": "integer"})",
         "", true},
        {"list_files", "List the project's files", "Files of the open project, without saved/.",
         R"("folder": {"type": "string", "description": "src, assets/models..."},
            "contains": {"type": "string", "description": "Only those with this in the path"})",
         "", true},
        {"read_file", "Read a file", "A text file of the open project.",
         R"("path": {"type": "string"}, "from_line": {"type": "integer"}, "lines": {"type": "integer"})",
         "path", true},
        {"write_file", "Write a file",
         "Writes a text file of the open project, whole: what was in it is replaced.",
         R"("path": {"type": "string"}, "text": {"type": "string"})", "path,text", false, true},
    };
    return tools;
}

}  // namespace mst
