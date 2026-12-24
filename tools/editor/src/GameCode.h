#pragma once
/**
 * GameCode.h - the open project's own code: builds it with CMake in the background, loads the DLL,
 * and puts a new one in the place of the old without closing the scene.
 */
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "GameBuild.h"
#include "engine/core/GameModule.h"

namespace mst {

class Document;

void LogBuild(Level level, const std::string& line);  // what a build says, to the Console

class GameCode {
   public:
    // The project has code to build.
    bool HasSource() const;
    // This editor can load game code (it was built with SE_ENGINE_SHARED).
    static bool Supported();

    bool Loaded() const {
        return module_.IsLoaded();
    }
    bool Building() const {
        return build_.Running();
    }
    // What to show: "Game code loaded", "Building game code...", ...
    const std::string& Status() const {
        return status_;
    }

    // Of the last build.
    const std::vector<std::string>& Errors() const {
        return errors_;
    }

    // The DLL of the last build, before a scene is open. Builds when there is none, or when the
    // engine is newer.
    void LoadAtStart() {
        Load(false);
    }
    void Build();

    // Told when code was loaded, and before it goes.
    std::function<void(const se::GameModule&)> loaded;
    std::function<void()>                      unloading;

    void Update(Document& document);  // every frame

   private:
    void Load(bool built);
    void Swap(Document& document);

    se::GameModule           module_;
    GameBuild                build_;
    std::string              status_ = "No game code";
    std::vector<std::string> errors_;
};

}  // namespace mst
