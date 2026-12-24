#pragma once
/**
 * Exporter.h - makes a folder with a game that runs by itself: builds the game's code, then copies
 * the player, the DLLs, the engine's assets and the project's. Used by the editor, its MCP tool
 * and `monster_editor --export`.
 */
#include <atomic>
#include <filesystem>
#include <future>
#include <string>
#include <vector>

#include "GameBuild.h"

namespace mst {

class Exporter {
   public:
    // How it ended; the exit codes of monster_editor --export.
    enum class Result { Done = 0, Wrong = 1, CodeFailed = 2, FilesFailed = 3 };

    ~Exporter();

    // build/<name>/ of the project, which its .gitignore leaves out.
    static std::filesystem::path DefaultFolder(const std::filesystem::path& project,
                                               const std::string&           name);

    // `project` is its folder. False if it cannot be exported: Ended() is then Wrong, with
    // Errors(). What is in `folder` is replaced, if it is an earlier export; anything else is left
    // alone.
    bool Start(const std::filesystem::path& project, const std::filesystem::path& folder,
               const Say& say);
    bool Running() const {
        return step_ != Step::None;
    }
    bool Update(const Say& say);  // every so often while it runs; true once, when it ended

    Result Ended() const {
        return result_;
    }
    const std::vector<std::string>& Errors() const {
        return errors_;
    }
    const std::filesystem::path& Folder() const {
        return folder_;
    }
    std::filesystem::path Program() const {  // the game's
        return folder_ / (name_ + ".exe");
    }
    // What to show: "Exporting the game...", "Export failed"... Empty before the first.
    const std::string& Status() const {
        return status_;
    }

   private:
    enum class Step { None, Code, Files };
    std::string Check() const;  // why the project cannot be exported there; empty if it can
    void        CopyFiles();
    std::string Files() const;  // why it failed
    bool        End(Result result, std::vector<std::string> errors, const Say& say);

    std::filesystem::path    project_, file_, folder_;
    std::string              name_;
    bool                     code_ = false;
    GameBuild                build_;
    std::future<std::string> files_;
    std::atomic<bool>        stop_{false};
    Step                     step_   = Step::None;
    Result                   result_ = Result::Done;
    std::vector<std::string> errors_;
    std::string              status_;
};

// monster_editor --export [folder] --project <folder>: without a window. The program's exit code.
int ExportFromArgs(int argc, char** argv);

}  // namespace mst
