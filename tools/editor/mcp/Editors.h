#pragma once
/**
 * Editors.h - finds the editors that are open, starts them, and talks to one (remote/Remote.h).
 */
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "Pipe.h"

namespace mst {

class Editors {
   public:
    // Called while waiting; true to give up.
    using Waiting = std::function<bool()>;

    explicit Editors(std::filesystem::path project) : project_(std::move(project)) {}

    // Runs a tool in the editor in use. `result` is JSON: {"content": [...], "isError": ...}.
    // False with what is wrong.
    bool Run(const std::string& tool, const std::string& arguments, int seconds,
             const Waiting& waiting, std::string& result, std::string& error);

    // Uses the editor with this project, started if it is not open.
    bool Open(const std::filesystem::path& project, const Waiting& waiting, std::string& error);

    struct Found {
        std::string pipe, project, folder;
    };
    std::vector<Found> All();

   private:
    bool Choose(std::string& error);  // connects, if it is not
    bool Ask(PipeClient& client, const std::string& tool, const std::string& arguments,
             int milliseconds, const Waiting& waiting, std::string& result, std::string& error);

    std::filesystem::path project_;  // the one to work in; empty: the only one that is open
    PipeClient            client_;
    int                   next_ = 1;
};

}  // namespace mst
