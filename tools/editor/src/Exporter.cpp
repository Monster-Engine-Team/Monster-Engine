#include "Exporter.h"

#include <chrono>
#include <iostream>
#include <thread>

#include "ExportedGame.h"
#include "GameCode.h"
#include "Platform.h"
#include "engine/core/Project.h"
#include "engine/ecs/SceneFile.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

bool Same(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

// `path`, which may not exist yet, is `folder` or something in it.
bool IsIn(fs::path path, const fs::path& folder) {
    for (;; path = path.parent_path()) {
        if (Same(path, folder)) return true;
        if (path == path.parent_path()) return false;
    }
}

bool EmptyOrMissing(const fs::path& folder) {
    std::error_code ec;
    return !fs::exists(folder, ec) || (fs::is_directory(folder, ec) && fs::is_empty(folder, ec));
}

// Deletes only what an export made.
bool RemoveExport(const fs::path& folder) {
    ExportedGame    game;
    std::error_code ec;
    if (!EmptyOrMissing(folder) && !ReadExportedGame(folder, game)) return false;
    fs::remove_all(folder, ec);
    return !ec;
}

fs::path Beside(const fs::path& folder, const char* suffix) {
    fs::path other = folder;
    other += suffix;
    return other;
}

// The engine's assets: beside this program, or a folder above (a build has one per configuration).
fs::path EngineAssets() {
    std::error_code ec;
    for (const fs::path& base : {ProgramFolder(), ProgramFolder().parent_path()})
        if (fs::exists(base / "assets" / "shaders", ec)) return base / "assets";
    return {};
}

}  // namespace

Exporter::~Exporter() {
    stop_ = true;
    if (files_.valid()) files_.wait();  // (for the file being copied)
}

fs::path Exporter::DefaultFolder(const fs::path& project, const std::string& name) {
    return project / "build" / name;
}

bool Exporter::Start(const fs::path& project, const fs::path& folder, const Say& say) {
    if (Running()) return false;
    std::error_code ec;
    se::ProjectInfo info;
    std::string     error;
    errors_.clear();
    if (!se::Project::Read(project, info, &error)) {
        End(Result::Wrong, {error}, say);
        return false;
    }
    project_ = fs::canonical(fs::is_directory(project, ec) ? project : project.parent_path(), ec);
    name_    = info.name;
    folder_  = folder.empty() ? DefaultFolder(project_, name_) : fs::absolute(folder, ec);
    folder_  = fs::weakly_canonical(folder_, ec);
    if (!folder_.has_filename()) folder_ = folder_.parent_path();  // ("C:/Games/" with its slash)
    for (fs::directory_iterator it(project_, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == se::Project::kExtension) file_ = it->path();
    code_ = GameBuild::HasSource(project_);

    if (std::string why = Check(); !why.empty()) {
        End(Result::Wrong, {why}, say);
        return false;
    }
    if (info.startScene.empty()) {
        End(Result::Wrong,
            {"the project has no start scene: open one, then File > Open this scene at start"},
            say);
        return false;
    }
    const fs::path scene = project_ / FromUtf8(info.startScene);
    if (!fs::is_regular_file(scene, ec) || !IsIn(scene, project_ / "assets") ||
        scene.extension() != se::SceneFile::kExtension) {
        End(Result::Wrong,
            {"the start scene must be a .mstscene file in assets/: " + info.startScene}, say);
        return false;
    }
    status_ = "Exporting the game...";
    say(Level::Info, "Exporting " + name_ + " to " + ToUtf8(folder_));
    if (code_) {
        step_ = Step::Code;
        build_.Start(project_, say);
    } else {
        CopyFiles();
    }
    return true;
}

std::string Exporter::Check() const {
#ifdef _DEBUG
    return "a Debug build of the editor cannot export: Windows' debug libraries may not be given "
           "to others. Use a RelWithDebInfo or Release build";
#endif
    std::error_code ec;
    if (!GameCode::Supported()) return "this editor was built without SE_ENGINE_SHARED";
    if (!fs::exists(ProgramFolder() / "monster_player.exe", ec))
        return "monster_player.exe is not beside the editor: build it";
    if (!fs::exists(ProgramFolder() / "runtime" / "vcruntime140.dll", ec))
        return "the runtime/ folder with the C++ runtime is not beside the editor: build "
               "monster_player";
    if (EngineAssets().empty()) return "the engine's assets are not beside the editor";
    if (!folder_.has_relative_path()) return "choose a folder, not a whole drive";
    if (IsIn(project_, folder_)) return "the project is in that folder: " + ToUtf8(folder_);
    for (const char* own : {"assets", "src", "saved", ".git"})
        if (IsIn(folder_, project_ / own))
            return std::string("not inside the project's ") + own + "/: " + ToUtf8(folder_);
    ExportedGame game;
    if (!EmptyOrMissing(folder_) && !ReadExportedGame(folder_, game))
        return "the folder has something else in it: " + ToUtf8(folder_);
    return {};
}

void Exporter::CopyFiles() {
    step_  = Step::Files;
    stop_  = false;
    files_ = std::async(std::launch::async, [this] {
        std::string error;
        try {
            error = Files();
        } catch (const std::exception& e) { error = e.what(); }
        if (!error.empty()) RemoveExport(Beside(folder_, ".new"));
        return error;
    });
}

// The new export is made beside the old one, then put in its place: a failure leaves the old.
std::string Exporter::Files() const {
    const fs::path fresh = Beside(folder_, ".new"), old = Beside(folder_, ".old");
    if (!RemoveExport(fresh)) return "cannot empty " + ToUtf8(fresh);
    if (!RemoveExport(old)) return "cannot empty " + ToUtf8(old);

    std::error_code ec;
    fs::create_directories(fresh, ec);
    if (ec) return "cannot create " + ToUtf8(fresh);
    std::string error;
    // First, so that a copy cut short is known as an export, and cleaned the next time.
    const std::string library = code_ ? name_ + ".dll" : std::string();
    if (!WriteExportedGame(file_, fresh, {library}, &error)) return error;

    const auto copy = [&](const fs::path& from, const fs::path& to) {
        if (stop_) return error = "stopped", false;
        std::error_code failed;
        fs::create_directories(to.parent_path(), failed);
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, failed);
        if (failed)
            error = "cannot copy " + ToUtf8(from) + " to " + ToUtf8(to) + " (error " +
                    std::to_string(failed.value()) + ")";
        return !failed;
    };
    const auto libraries = [&](const fs::path& from) {
        std::error_code failed;
        for (fs::directory_iterator it(from, failed), end; !failed && it != end;
             it.increment(failed))
            if (it->path().extension() == ".dll" &&
                !copy(it->path(), fresh / it->path().filename()))
                return false;
        if (failed) error = "cannot read " + ToUtf8(from);
        return !failed;
    };
    const auto tree = [&](const fs::path& from, const fs::path& to) {
        std::error_code failed;
        for (fs::recursive_directory_iterator it(from, failed), end; !failed && it != end;
             it.increment(failed))
            if (it->is_regular_file() &&
                !copy(it->path(), to / it->path().lexically_relative(from)))
                return false;
        if (failed) error = "cannot read " + ToUtf8(from);
        return !failed;
    };
    if (!copy(ProgramFolder() / "monster_player.exe", fresh / (name_ + ".exe")) ||
        !libraries(ProgramFolder()) || !libraries(ProgramFolder() / "runtime"))
        return error;
    if (code_) {
        // With the DLLs that the game's own CMakeLists.txt puts beside it.
        const fs::path made = GameBuild::Library(project_, name_);
        if (!fs::exists(made, ec)) return "the build did not make " + ToUtf8(made);
        if (!libraries(made.parent_path())) return error;
    }
    // The engine's assets, and over them the project's: the order in which a game finds them.
    for (const char* own : {"shaders", "fonts", "config"})
        if (!tree(EngineAssets() / own, fresh / "assets" / own)) return error;
    if (!tree(project_ / "assets", fresh / "assets")) return error;

    const std::string busy =
        "cannot replace " + ToUtf8(folder_) + ": close the game, and what else uses that folder";
    if (fs::exists(folder_, ec)) {
        fs::rename(folder_, old, ec);
        if (ec) return busy;
    }
    fs::rename(fresh, folder_, ec);
    if (ec) {
        fs::rename(old, folder_, ec);
        return busy;
    }
    RemoveExport(old);
    return {};
}

bool Exporter::Update(const Say& say) {
    if (step_ == Step::Code) {
        if (!build_.Update(say)) return false;
        if (!build_.Errors().empty()) return End(Result::CodeFailed, build_.Errors(), say);
        say(Level::Info, "Copying the files");
        CopyFiles();
        return false;
    }
    if (step_ != Step::Files ||
        files_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    const std::string error = files_.get();
    return error.empty() ? End(Result::Done, {}, say) : End(Result::FilesFailed, {error}, say);
}

bool Exporter::End(Result result, std::vector<std::string> errors, const Say& say) {
    step_   = Step::None;
    result_ = result;
    errors_ = std::move(errors);
    status_ = result == Result::Done ? "Game exported" : "Export failed";
    if (result == Result::Done) {
        say(Level::Info, "Exported: " + ToUtf8(folder_));
    } else if (result == Result::CodeFailed) {
        say(Level::Error, "The game was not exported: its code did not build");
    } else {
        say(Level::Error, "The game was not exported: " + errors_.front());
    }
    return true;
}

int ExportFromArgs(int argc, char** argv) {
    fs::path project, folder;
    bool     wrong = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg   = argv[i];
        const bool        value = i + 1 < argc && !std::string(argv[i + 1]).starts_with("--");
        if (arg == "--export") {
            if (value) folder = argv[++i];
        } else if (arg == "--project" && value) {
            project = argv[++i];
        } else {
            wrong = true;
        }
    }
    if (wrong || project.empty()) {
        std::cerr << "monster_editor --export [folder] --project <folder>\n"
                     "Makes a folder with the game, to run without the engine: build/<name>/ of "
                     "the project if none is given.\n"
                     "Exit code: 0 done, 1 wrong arguments or project, 2 the code did not build, "
                     "3 the files cannot be written.\n";
        return static_cast<int>(Exporter::Result::Wrong);
    }
    const Say say = [](Level level, const std::string& line) {
        (level == Level::Error ? std::cerr : std::cout) << line << std::endl;
    };
    Exporter exporter;
    if (exporter.Start(project, folder, say))
        while (!exporter.Update(say)) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return static_cast<int>(exporter.Ended());
}

}  // namespace mst
