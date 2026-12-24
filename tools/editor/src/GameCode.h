#pragma once
/**
 * GameCode.h - the open project's own code: compiles it with CMake in the background, loads the DLL,
 * and puts a new one in the place of the old without closing the scene.
 */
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
    void Compile();

    // Told when code was loaded, and before it goes.
    std::function<void(const se::GameModule&)> loaded;
    std::function<void()>                      unloading;

    void Update(Document& document);  // every frame

   private:
    void Load(bool built);
    void Swap(Document& document);

    se::GameModule           module_;
    CodeCompiler                compiler_;
    std::string              status_ = "No game code";
    std::vector<std::string> errors_;
};

}  // namespace mst
