#pragma once
/**
 * GameBuild.h - compiles a project's src/ with CMake, in the background, as this engine was built.
 */
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "Platform.h"

namespace mst {

enum class Level { Info, Warning, Error };
using Say = std::function<void(Level, const std::string&)>;

class GameBuild {
   public:
    // The project has code to build.
    static bool HasSource(const std::filesystem::path& project);
    // The DLL that a build makes.
    static std::filesystem::path Library(const std::filesystem::path& project,
                                         const std::string&           name);

    void Start(const std::filesystem::path& project, const Say& say);
    bool Running() const {
        return step_ != Step::None;
    }
    // Every so often while it runs: says what the compiler wrote. True once, when the build ended.
    bool Update(const Say& say);

    // Of the last build; empty if it went well.
    const std::vector<std::string>& Errors() const {
        return errors_;
    }

   private:
    enum class Step { None, Configure, Compile };
    void Run(Step step, const Say& say);

    std::filesystem::path    project_;
    Command                  command_;
    Step                     step_   = Step::None;
    bool                     failed_ = false;  // it could not start: Update says that it ended
    std::vector<std::string> errors_;
};

}  // namespace mst
