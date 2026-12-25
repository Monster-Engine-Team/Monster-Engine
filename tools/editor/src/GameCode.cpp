#include "GameCode.h"

#include "Document.h"
#include "Toolchain.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path Library() {
    return CodeCompiler::Library(se::Project::Root(), se::Project::Info().name);
}

// The engine beside this program was built after the game's code: what they share may have another
// layout now, and loading it would crash.
bool OlderThanEngine(const fs::path& library) {
    if (StaleBuild(se::Project::Root())) return true;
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

void LogBuild(Level level, const std::string& line) {
    if (level == Level::Error) {
        SE_LOG_ERROR("{}", line);
    } else if (level == Level::Warning) {
        SE_LOG_WARN("{}", line);
    } else {
        se::Logger()->info("{}", line);
    }
}

bool GameCode::Supported() {
#ifdef SE_SHARED
    return true;
#else
    return false;
#endif
}

bool GameCode::HasSource() const {
    return CodeCompiler::HasSource(se::Project::Root());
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
        // (a new project, or one just cloned; after compiling, one that makes no such file)
        if (built) {
            status_ = "Game code not found";
            errors_.push_back("the compiler did not make " + ToUtf8(Library()));
            SE_LOG_ERROR("The compiler did not make {}", ToUtf8(Library()));
        } else {
            Compile();
        }
        return;
    }
    if (OlderThanEngine(Library())) {
        if (!built) {
            se::Logger()->info("The engine is newer than the game code: compiling it again");
            Compile();
            return;
        }
        // (The compiler had nothing to do and left the file as it was: it is right for this engine.)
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

void GameCode::Compile() {
    if (Compiling() || !Supported() || !HasSource()) return;
    errors_.clear();
    status_ = "Compiling game code...";
    compiler_.Start(se::Project::Root(), LogBuild);
}

void GameCode::Update(Document& document) {
    if (!compiler_.Update(LogBuild)) return;
    errors_ = compiler_.Errors();
    if (errors_.empty()) {
        Swap(document);
        return;
    }
    status_ = "Compile failed";
    SE_LOG_ERROR("The game code did not compile; {}",
                 Loaded() ? "the one loaded stays" : "none is loaded");
}

void GameCode::Swap(Document& document) {
    if (unloading) unloading();
    document.LetGo();
    module_.Unload();
    Load(true);
    document.TakeBack();
}

}  // namespace mst
