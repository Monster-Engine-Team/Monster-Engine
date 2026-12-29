#pragma once
/**
 * GameCode.h - the open project's own code: compiles it with CMake in the background, loads the DLL,
 * and puts a new one in the place of the old without closing the scene.
 */
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "CodeCompiler.h"
#include "engine/core/GameModule.h"

namespace mst {

class Document;

void LogBuild(Level level, const std::string& line);  // what the compiler says, to the Console

class GameCode {
   public:
    // The project has code to compile.
    bool HasSource() const;
    // This editor can load game code (it was built with SE_ENGINE_SHARED).
    static bool Supported();

    bool Loaded() const {
        return module_.IsLoaded();
    }
    bool Compiling() const {
        return compiler_.Running();
    }
    // It ends with the code that was asked for loaded, or with Errors().
    bool Busy() const {
        return Compiling() || (ready_ && !byItself_);
    }
    // What to show: "Game code loaded", "Compiling game code...", ...
    const std::string& Status() const {
        return status_;
    }

    // Of the last time it was compiled.
    const std::vector<std::string>& Errors() const {
        return errors_;
    }

    // The DLL made last, before a scene is open. Compiles when there is none, or when the
    // engine is newer.
    void LoadAtStart() {
        Load(false);
    }
    // Asked for while it compiles, it compiles once more: files may have changed since it began.
    void Compile();
    // Every frame while the user is in the editor: compiles when a source file was changed, as in
    // the code editor they come from.
    void CompileIfChanged();

    // The user's choice, kept for every project.
    static bool Automatic();
    static void SetAutomatic(bool on);

    // Told when code was loaded, and before it goes.
    std::function<void(const se::GameModule&)> loaded;
    std::function<void()>                      unloading;

    // Every frame. `busy`: the user holds something (a slider, a gizmo), or the game is being
    // built. Code compiled by itself waits for that, and for the game that plays to stop.
    void Update(Document& document, bool busy);

   private:
    void Start(bool byItself);
    void Load(bool built);
    void Swap(Document& document);

    se::GameModule           module_;
    CodeCompiler                compiler_;
    std::string              status_ = "No game code";
    std::vector<std::string> errors_;

    bool     byItself_ = false;         // the compilation: nobody asked for it
    bool     again_    = false;         // asked for meanwhile
    bool     ready_    = false;         // compiled, not loaded yet
    uint64_t compiled_ = 0, seen_ = 0;  // the source files, as last compiled and last looked at
    std::chrono::steady_clock::time_point look_;  // the next time
};

}  // namespace mst
