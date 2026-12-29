#include "CodeCompiler.h"

#include <fstream>
#include <map>

#include "Toolchain.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path BuildFolder(const fs::path& project) {
    return project / "saved" / "build";
}

std::string Slashed(const fs::path& path) {
    return ToUtf8(fs::path(path.generic_wstring()));
}

bool IsError(const std::string& line) {
    return line.find(": error") != std::string::npos ||
           line.find(": fatal error") != std::string::npos || line.starts_with("CMake Error");
}

// The build folder was made for this project (it may be a copy of another) with these very tools.
// Then CMake need not run first: the build itself runs it again when a CMakeLists.txt changes, or a
// source file comes or goes.
bool Configured(const fs::path& project, const Toolchain& tools) {
    const fs::path  build = BuildFolder(project);
    std::error_code ec;
    if (!fs::exists(build / "CMakeFiles" / "generate.stamp", ec))
        return false;  // (Visual Studio's)
    std::map<std::string, std::string> cache;
    std::ifstream                      in(build / "CMakeCache.txt");
    for (std::string line; std::getline(in, line);) {
        const size_t colon = line.find(':'), equals = line.find('=');
        if (colon < equals && equals != std::string::npos)
            cache[line.substr(0, colon)] = line.substr(equals + 1);
    }
    return fs::equivalent(FromUtf8(cache["CMAKE_HOME_DIRECTORY"]), project, ec) &&
           cache["CMAKE_GENERATOR"] == MST_GENERATOR &&
           cache["CMAKE_GENERATOR_PLATFORM"] == MST_PLATFORM &&
           cache["CMAKE_GENERATOR_TOOLSET"] == MST_TOOLSET &&
           cache["CMAKE_COMMAND"] == Slashed(tools.cmake) &&
           cache["MONSTER_ENGINE"] == Slashed(tools.sdk) &&
           (tools.visualStudio.empty() ||
            cache["CMAKE_GENERATOR_INSTANCE"] == Slashed(tools.visualStudio));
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
    step_ = step;
    std::vector<std::string> args;
    Toolchain                tools;
    std::string              error;
    if (!FindToolchain(tools, &error) ||
        (step == Step::Configure && !RenewBuild(project_, tools, &error))) {
        failed_ = true;
        errors_.push_back(error);
        say(Level::Error, error);
        return;
    }
    if (step == Step::Configure && Configured(project_, tools)) step = step_ = Step::Compile;
    if (step == Step::Configure) {
        args = {ToUtf8(tools.cmake),
                "-S",
                ToUtf8(project_),
                "-B",
                ToUtf8(BuildFolder(project_)),
                "-G",
                MST_GENERATOR,
                "-DMONSTER_ENGINE=" + Slashed(tools.sdk),
                "-DCMAKE_BUILD_TYPE=" MST_CONFIG};
        // (A cache that came with a copied project, or of other tools, would be refused.)
        std::error_code ec;
        if (fs::exists(BuildFolder(project_) / "CMakeCache.txt", ec)) args.push_back("--fresh");
        if (*MST_PLATFORM) args.insert(args.end(), {"-A", MST_PLATFORM});
        if (*MST_TOOLSET) args.insert(args.end(), {"-T", MST_TOOLSET});
        if (!tools.visualStudio.empty())
            args.push_back("-DCMAKE_GENERATOR_INSTANCE=" + Slashed(tools.visualStudio));
    } else {
        args = {ToUtf8(tools.cmake), "--build", ToUtf8(BuildFolder(project_)), "--config",
                MST_CONFIG};
        // (Without node reuse: the helpers MSBuild leaves running would hold the output open.)
        if (std::string(MST_GENERATOR).starts_with("Visual Studio"))
            args.insert(args.end(),
                        {"--", "/m", "/nologo", "/verbosity:minimal", "/nodeReuse:false"});
    }
    if (command_.Start(args, project_, &error)) return;
    failed_ = true;
    errors_.push_back("cannot run " + ToUtf8(tools.cmake) + ": " + error);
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
