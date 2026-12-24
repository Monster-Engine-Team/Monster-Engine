#pragma once
/**
 * Project - a game's folder, kept apart from the engine's.
 *
 *   MyGame/
 *     MyGame.mstproj   name, engine version, first scene (JSON)
 *     assets/          the game's scenes, models, materials
 *     src/             the game's code
 *     saved/           this machine only: cache, logs, layout, key bindings (not in git)
 *
 * Open makes the project's folder the working directory, so "assets/..." means the project's
 * files. What the engine reads for itself (shaders, fonts, config) goes through ResolveAsset:
 * the project's file if there is one, else the engine's.
 *
 * Open the project before creating the Application. Without a project nothing changes: assets/
 * is read from the working directory.
 */
#include <filesystem>
#include <string>

namespace se {

struct ProjectInfo {
    std::string name;
    std::string engineVersion;  // the engine that last wrote the file; empty = this one, in Create
    std::string startScene;     // relative to the project's folder; may be empty
};

class Project {
   public:
    static constexpr const char* kExtension = ".mstproj";

    // Makes the folder `dir` a new project: the file, assets/scenes, src and a .gitignore. Fails if
    // the name is not a letter followed by letters, digits or '_', or if `dir` holds a project.
    static bool Create(const std::filesystem::path& dir, const ProjectInfo& info,
                       std::string* error = nullptr);

    // Reads a project's file without opening it. `path` is the file or its folder.
    static bool Read(const std::filesystem::path& path, ProjectInfo& out,
                     std::string* error = nullptr);

    // Opens a project and locks it: a second program that opens it fails, until this one closes
    // it or ends. `saved` is the folder to use in place of the project's saved/: an exported game
    // may be where its player cannot write.
    static bool Open(const std::filesystem::path& path, std::string* error = nullptr,
                     const std::filesystem::path& saved = {});

    // Opens the project given as "--project <path>". True if there is none to open.
    static bool OpenFromArgs(int argc, char** argv, std::string* error = nullptr);

    // Writes the open project's file with another first scene.
    static bool SetStartScene(const std::string& scene, std::string* error = nullptr);

    static void Close();
    static bool IsOpen();

    // Empty while no project is open.
    static const ProjectInfo&    Info();
    static std::filesystem::path Root();
    static std::filesystem::path SavedDir();  // saved/, or the folder given to Open
};

// The folder that holds the engine's own assets/: the working directory at start, else the
// program's folder or the one above it.
std::filesystem::path EngineRoot();

// Where to read a file of the engine ("assets/shaders/..."): as given if it exists, else under
// EngineRoot. Returned as given when it is in neither.
std::filesystem::path ResolveAsset(const std::filesystem::path& path);

}  // namespace se
