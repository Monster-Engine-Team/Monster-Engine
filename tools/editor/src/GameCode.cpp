#include "GameCode.h"

#include "Document.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path BuildFolder() {
    return se::Project::SavedDir() / "build";
}
fs::path Library() {
    return BuildFolder() / "bin" / MST_CONFIG / (se::Project::Info().name + ".dll");
}

// The engine beside this program was built after the game's code: what they share may have another
// layout now, and loading it would crash.
bool OlderThanEngine(const fs::path& library) {
    std::error_code ec;
    const auto      made = fs::last_write_time(library, ec);
    for (fs::directory_iterator it(ProgramFolder(), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".dll" &&
            it->path().filename().string().starts_with("simple_engine") &&
            it->last_write_time(ec) > made)
            return true;
    return false;
}

}  // namespace

bool GameCode::Supported() {
#ifdef SE_SHARED
    return true;
#else
    return false;
#endif
}

bool GameCode::HasSource() const {
    std::error_code ec;
    return fs::exists(se::Project::Root() / "CMakeLists.txt", ec);
}

void GameCode::Load(bool built) {
    std::error_code ec;
    if (!HasSource()) return;
    if (!Supported()) {
        status_ = "Game code not available";
        SE_LOG_WARN(
            "This editor cannot load game code: the engine was built without SE_ENGINE_SHARED");
        return;
    }
    if (!fs::exists(Library(), ec)) {
        // (a new project, or one just cloned; after a build, one that makes no such file)
        if (built) {
            status_ = "Game code not found";
            errors_.push_back("the build did not make " + ToUtf8(Library()));
            SE_LOG_ERROR("The build did not make {}", ToUtf8(Library()));
        } else {
            Build();
        }
        return;
    }
    if (OlderThanEngine(Library())) {
        if (!built) {
            se::Logger()->info("The engine is newer than the game code: building it again");
            Build();
            return;
        }
        // (The build had nothing to do and left the file as it was: it is right for this engine.)
        fs::last_write_time(Library(), fs::file_time_type::clock::now(), ec);
    }
    std::string error;
    const bool  loaded =
        module_.Load(Library(), se::Project::SavedDir() / "game", se::Project::Info().name, &error);
    status_ = loaded ? "Game code loaded" : "Game code failed to load";
    if (loaded) {
        se::Logger()->info("Game code loaded");
        if (this->loaded) this->loaded(module_);
    } else {
        errors_.push_back(error);
        SE_LOG_ERROR("Game code: {}", error);
    }
}

void GameCode::Build() {
    if (Building() || !Supported() || !HasSource()) return;
    errors_.clear();
    se::Logger()->info("Building the game code ({})", MST_CONFIG);
    Run(Step::Configure);
}

void GameCode::Run(Step step) {
    std::vector<std::string> args;
    if (step == Step::Configure) {
        args = {MST_CMAKE,
                "-S",
                ToUtf8(se::Project::Root()),
                "-B",
                ToUtf8(BuildFolder()),
                "-G",
                MST_GENERATOR,
                "-DMONSTER_ENGINE=" MST_SDK,
                "-DCMAKE_BUILD_TYPE=" MST_CONFIG};
        if (*MST_PLATFORM) args.insert(args.end(), {"-A", MST_PLATFORM});
        if (*MST_TOOLSET) args.insert(args.end(), {"-T", MST_TOOLSET});
    } else {
        args = {MST_CMAKE, "--build", ToUtf8(BuildFolder()), "--config", MST_CONFIG};
        // (Without node reuse: the helpers MSBuild leaves running would hold the output open.)
        if (std::string(MST_GENERATOR).starts_with("Visual Studio"))
            args.insert(args.end(),
                        {"--", "/m", "/nologo", "/verbosity:minimal", "/nodeReuse:false"});
    }
    std::string error;
    if (!command_.Start(args, se::Project::Root(), &error)) {
        errors_.push_back("cannot run " MST_CMAKE ": " + error);
        SE_LOG_ERROR("Cannot run {}: {}", MST_CMAKE, error);
        step_   = Step::None;
        status_ = "Build failed";
        return;
    }
    step_   = step;
    status_ = "Building game code...";
}

void GameCode::Update(Document& document) {
    if (!Building()) return;
    const bool ended = !command_.Running();  // (asked before the lines are taken: none is missed)
    for (const auto& line : command_.TakeLines()) {
        if (line.find("error") != std::string::npos &&
            (line.find(": error") != std::string::npos ||
             line.find(": fatal error") != std::string::npos || line.starts_with("CMake Error"))) {
            errors_.push_back(line);
            SE_LOG_ERROR("{}", line);
        } else if (line.find(": warning") != std::string::npos) {
            SE_LOG_WARN("{}", line);
        } else if (line.find_first_not_of(" \t") != std::string::npos) {
            se::Logger()->info("{}", line);
        }
    }
    if (!ended) return;
    if (command_.ExitCode() != 0) {
        step_   = Step::None;
        status_ = "Build failed";
        if (errors_.empty()) errors_.push_back("see the Console");
        SE_LOG_ERROR("The game code did not build; {}",
                     Loaded() ? "the one loaded stays" : "none is loaded");
    } else if (step_ == Step::Configure) {
        Run(Step::Compile);
    } else {
        step_ = Step::None;
        Swap(document);
    }
}

void GameCode::Swap(Document& document) {
    if (unloading) unloading();
    document.LetGo();
    module_.Unload();
    Load(true);
    document.TakeBack();
}

}  // namespace mst
