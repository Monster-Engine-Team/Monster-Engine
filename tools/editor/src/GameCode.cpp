#include "GameCode.h"

#include <fstream>
#include <set>
#include <utility>

#include "Document.h"
#include "Platform.h"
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

// A number that is another one when a source file is changed, added or removed.
uint64_t Sources() {
    static const std::set<fs::path> kinds = {".cpp", ".cc", ".c", ".h", ".hpp", ".inl"};
    uint64_t                        all   = 0;
    const auto add = [&](const fs::path& file, fs::file_time_type at, uint64_t size) {
        // (A sum: the order in which the files are found does not matter.)
        const auto time = static_cast<uint64_t>(at.time_since_epoch().count());
        all += (fs::hash_value(file) ^ (time * 0x9E3779B97F4A7C15ull)) * (size * 2 + 1);
    };
    std::error_code ec;
    const fs::path  root = se::Project::Root();
    for (fs::recursive_directory_iterator it(root / "src", ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code gone;
        if (it->is_regular_file(gone) && kinds.contains(it->path().extension()))
            add(it->path(), it->last_write_time(gone), it->file_size(gone));
    }
    const fs::path  list = root / "CMakeLists.txt";
    std::error_code none;
    if (const auto at = fs::last_write_time(list, none); !none)
        add(list, at, fs::file_size(list, none));
    return all;
}

// What Sources() was when the DLL was made.
fs::path MadeFrom() {
    return se::Project::SavedDir() / "game" / "sources.txt";
}

fs::path ByHandFile() {
    return UserDataFolder() / "compile-by-hand";
}

}  // namespace

bool GameCode::Automatic() {
    std::error_code ec;
    return !fs::exists(ByHandFile(), ec);
}

void GameCode::SetAutomatic(bool on) {
    std::error_code ec;
    if (on) {
        fs::remove(ByHandFile(), ec);
    } else {
        fs::create_directories(ByHandFile().parent_path(), ec);
        std::ofstream(ByHandFile()) << "Compile when the code changes: off in the Tools menu\n";
    }
}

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
    if (!built) {
        // Changed while no editor had the project open: CompileIfChanged will see it.
        compiled_     = Sources();
        uint64_t made = 0;
        if (std::ifstream(MadeFrom()) >> made && made != compiled_) compiled_ = 0;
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
    if (!Supported() || !HasSource()) return;
    if (Compiling()) {
        again_    = true;
        byItself_ = false;
        return;
    }
    Start(false);
}

void GameCode::Start(bool byItself) {
    byItself_ = byItself;
    again_ = ready_ = false;
    compiled_ = seen_ = Sources();
    errors_.clear();
    status_ = "Compiling game code...";
    compiler_.Start(se::Project::Root(), LogBuild);
}

void GameCode::CompileIfChanged() {
    const auto now = std::chrono::steady_clock::now();
    if (now < look_ || Compiling()) return;
    look_ = now + std::chrono::seconds(1);
    if (!Automatic() || !Supported() || !HasSource()) return;
    const uint64_t sources = Sources();
    const bool     still   = sources == std::exchange(seen_, sources);
    if (sources == compiled_) return;
    // (Twice the same: whoever writes the files is done.)
    look_ = now + std::chrono::milliseconds(250);
    if (!still) return;
    se::Logger()->info("The code changed: compiling it");
    Start(true);
}

void GameCode::Update(Document& document, bool busy) {
    if (compiler_.Update(LogBuild)) {
        if (again_) {
            Start(false);
            return;
        }
        errors_ = compiler_.Errors();
        ready_  = errors_.empty();
        if (ready_ && byItself_ && document.Playing())
            se::Logger()->info("Compiled: the new code is loaded when the game stops");
        if (ready_) {
            status_ = "Game code compiled";
            std::error_code ec;
            fs::create_directories(MadeFrom().parent_path(), ec);
            std::ofstream(MadeFrom()) << compiled_ << "\n";
        }
    } else if (!ready_) {
        return;
    }
    if (ready_) {
        if (byItself_ && (busy || document.Playing())) return;
        ready_ = false;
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
