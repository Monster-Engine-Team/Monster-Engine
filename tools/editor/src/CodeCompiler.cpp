#include "CodeCompiler.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path BuildFolder(const fs::path& project) {
    return project / "saved" / "build";
}

bool IsError(const std::string& line) {
    return line.find(": error") != std::string::npos ||
           line.find(": fatal error") != std::string::npos || line.starts_with("CMake Error");
}

}  // namespace

bool CodeCompiler::HasSource(const fs::path& project) {
    std::error_code ec;
    return fs::exists(project / "CMakeLists.txt", ec);
}

fs::path CodeCompiler::Library(const fs::path& project, const std::string& name) {
    return BuildFolder(project) / "bin" / MST_CONFIG / (name + ".dll");
}

void CodeCompiler::Start(const fs::path& project, const Say& say) {
    project_ = project;
    errors_.clear();
    failed_ = false;
    say(Level::Info, "Compiling the game code (" MST_CONFIG ")");
    Run(Step::Configure, say);
}

void CodeCompiler::Run(Step step, const Say& say) {
    std::vector<std::string> args;
    if (step == Step::Configure) {
        args = {MST_CMAKE,
                "-S",
                ToUtf8(project_),
                "-B",
                ToUtf8(BuildFolder(project_)),
                "-G",
                MST_GENERATOR,
                "-DMONSTER_ENGINE=" MST_SDK,
                "-DCMAKE_BUILD_TYPE=" MST_CONFIG};
        if (*MST_PLATFORM) args.insert(args.end(), {"-A", MST_PLATFORM});
        if (*MST_TOOLSET) args.insert(args.end(), {"-T", MST_TOOLSET});
    } else {
        args = {MST_CMAKE, "--build", ToUtf8(BuildFolder(project_)), "--config", MST_CONFIG};
        // (Without node reuse: the helpers MSBuild leaves running would hold the output open.)
        if (std::string(MST_GENERATOR).starts_with("Visual Studio"))
            args.insert(args.end(),
                        {"--", "/m", "/nologo", "/verbosity:minimal", "/nodeReuse:false"});
    }
    step_ = step;
    std::string error;
    if (command_.Start(args, project_, &error)) return;
    failed_ = true;
    errors_.push_back("cannot run " MST_CMAKE ": " + error);
    say(Level::Error, errors_.back());
}

bool CodeCompiler::Update(const Say& say) {
    if (!Running()) return false;
    if (!failed_) {
        // (Asked before the lines are taken: none is missed.)
        const bool ended = !command_.Running();
        for (const auto& line : command_.TakeLines()) {
            if (IsError(line)) {
                errors_.push_back(line);
                say(Level::Error, line);
            } else if (line.find(": warning") != std::string::npos) {
                say(Level::Warning, line);
            } else if (line.find_first_not_of(" \t") != std::string::npos) {
                say(Level::Info, line);
            }
        }
        if (!ended) return false;
        if (command_.ExitCode() == 0) {
            errors_.clear();  // (a tool may write "error" and go on)
            if (step_ == Step::Configure) {
                Run(Step::Compile, say);
                return false;
            }
        } else if (errors_.empty()) {
            errors_.push_back("the compiler ended with code " +
                              std::to_string(command_.ExitCode()));
        }
    }
    step_ = Step::None;
    return true;
}

}  // namespace mst
