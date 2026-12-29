#include "engine/core/Project.h"

#include <Version.h>
#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace se {
namespace {

constexpr int kFormat = 1;

struct State {
    bool        open = false;
    ProjectInfo info;
    fs::path    root;
    fs::path    saved;
    fs::path    before;  // the working directory before Open
#ifdef _WIN32
    HANDLE lock = INVALID_HANDLE_VALUE;
#else
    int lock = -1;
#endif
};

State& S() {
    static State s;
    return s;
}

bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

bool ValidName(const std::string& name) {
    const auto letter = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    return !name.empty() && letter(static_cast<unsigned char>(name[0])) &&
           std::all_of(name.begin(), name.end(), [&](unsigned char c) {
               return letter(c) || (c >= '0' && c <= '9') || c == '_';
           });
}

// The project file that `path` names: itself, or the only one in the folder.
bool FindFile(const fs::path& path, fs::path& out, std::string* error) {
    std::error_code ec;
    if (fs::is_regular_file(path, ec)) {
        if (path.extension() != Project::kExtension)
            return Fail(error, "not a project file: " + path.string());
        out = path;
        return true;
    }
    if (!fs::is_directory(path, ec)) return Fail(error, "not found: " + path.string());
    std::vector<fs::path> files;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == Project::kExtension) files.push_back(it->path());
    if (ec) return Fail(error, "cannot read the folder " + path.string());
    if (files.empty())
        return Fail(error, std::string("no ") + Project::kExtension + " file in " + path.string());
    if (files.size() > 1)
        return Fail(error, std::string("more than one ") + Project::kExtension + " file in " +
                               path.string());
    out = files[0];
    return true;
}

bool Lock(State& s, const fs::path& file) {
#ifdef _WIN32
    // Shared with no one, and gone with the program even if it crashes.
    s.lock = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    return s.lock != INVALID_HANDLE_VALUE;
#else
    s.lock = ::open(file.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (s.lock < 0) return false;
    if (::flock(s.lock, LOCK_EX | LOCK_NB) == 0) return true;
    ::close(s.lock);
    s.lock = -1;
    return false;
#endif
}

void Unlock(State& s) {
#ifdef _WIN32
    if (s.lock != INVALID_HANDLE_VALUE) CloseHandle(s.lock);
    s.lock = INVALID_HANDLE_VALUE;
#else
    if (s.lock >= 0) ::close(s.lock);
    s.lock = -1;
#endif
}

fs::path ProgramDir() {
#ifdef _WIN32
    std::vector<wchar_t> name(32768);
    const DWORD n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    return n ? fs::path(std::wstring(name.data(), n)).parent_path() : fs::path();
#else
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

bool Write(const fs::path& file, const ProjectInfo& info, std::string* error) {
    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    w.StartObject();
    w.Key("format"), w.Int(kFormat);
    w.Key("name"), w.String(info.name.c_str());
    w.Key("engine"), w.String(info.engineVersion.c_str());
    w.Key("startScene"), w.String(info.startScene.c_str());
    w.EndObject();

    std::ofstream out(file, std::ios::binary);
    out << json.GetString() << '\n';
    out.close();
    if (!out) return Fail(error, "cannot write " + file.string());
    return true;
}

}  // namespace

bool Project::Create(const fs::path& dir, const ProjectInfo& info, std::string* error) {
    if (!ValidName(info.name))
        return Fail(error,
                    "a project's name starts with a letter and has only letters, digits and '_'");
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == kExtension)
            return Fail(error, "the folder already holds a project: " + dir.string());
    for (const char* sub : {"assets/scenes", "src"}) {
        fs::create_directories(dir / sub, ec);
        if (ec) return Fail(error, "cannot create " + (dir / sub).string() + ": " + ec.message());
    }

    ProjectInfo written = info;
    if (written.engineVersion.empty()) written.engineVersion = SIMPLEENGINE_VERSION_STRING;
    if (!Write(dir / (info.name + kExtension), written, error)) return false;

    if (!fs::exists(dir / ".gitignore", ec))
        std::ofstream(dir / ".gitignore", std::ios::binary) << ".vscode/\nbuild/\nsaved/\n";
    return true;
}

bool Project::SetStartScene(const std::string& scene, std::string* error) {
    if (!IsOpen()) return Fail(error, "no project is open");
    ProjectInfo info = S().info;
    info.startScene    = scene;
    info.engineVersion = SIMPLEENGINE_VERSION_STRING;
    if (!Write(S().root / (info.name + kExtension), info, error)) return false;
    S().info = std::move(info);
    return true;
}

bool Project::Read(const fs::path& path, ProjectInfo& out, std::string* error) {
    fs::path file;
    if (!FindFile(path, file, error)) return false;
    std::ifstream in(file, std::ios::binary);
    if (!in) return Fail(error, "cannot read " + file.string());
    std::stringstream text;
    text << in.rdbuf();

    rapidjson::Document doc;
    doc.Parse(text.str().c_str());
    if (doc.HasParseError())
        return Fail(error, file.string() + ": " + rapidjson::GetParseError_En(doc.GetParseError()) +
                               " (at byte " + std::to_string(doc.GetErrorOffset()) + ")");
    if (!doc.IsObject()) return Fail(error, file.string() + ": not a project");
    const auto string = [&doc](const char* key) {
        const auto it = doc.FindMember(key);
        return it != doc.MemberEnd() && it->value.IsString() ? std::string(it->value.GetString())
                                                             : std::string();
    };
    const auto format = doc.FindMember("format");
    if (format == doc.MemberEnd() || !format->value.IsInt())
        return Fail(error, file.string() + ": no \"format\"");
    if (format->value.GetInt() > kFormat)
        return Fail(error, file.string() + ": made by a newer engine (" + string("engine") + ")");

    ProjectInfo info{string("name"), string("engine"), string("startScene")};
    if (!ValidName(info.name))
        return Fail(error, file.string() + ": \"name\" is missing or not valid");
    out = std::move(info);
    return true;
}

bool Project::Open(const fs::path& path, std::string* error, const fs::path& saved) {
    State& s = S();
    if (s.open) return Fail(error, "a project is already open: " + s.root.string());
    fs::path    file;
    ProjectInfo info;
    if (!FindFile(path, file, error) || !Read(file, info, error)) return false;

    EngineRoot();  // (found from the working directory, which is about to change)
    std::error_code ec;
    const fs::path  root = fs::canonical(file, ec).parent_path();
    if (ec) return Fail(error, "cannot open " + file.string() + ": " + ec.message());
    const fs::path own = saved.empty() ? root / "saved" : fs::absolute(saved, ec);
    fs::create_directories(own, ec);
    if (ec) return Fail(error, "cannot create " + own.string() + ": " + ec.message());
    if (!Lock(s, own / "project.lock"))
        return Fail(error, info.name + " is already open in another program");

    s.before = fs::current_path(ec);
    fs::current_path(root, ec);
    if (ec) {
        Unlock(s);
        return Fail(error, "cannot enter " + root.string() + ": " + ec.message());
    }
    s.info = std::move(info), s.root = root, s.saved = own, s.open = true;
    return true;
}

bool Project::OpenFromArgs(int argc, char** argv, std::string* error) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") != 0) continue;
        if (i + 1 >= argc) return Fail(error, "--project needs a folder or a project file");
        return Open(argv[i + 1], error);
    }
    return true;
}

void Project::Close() {
    State& s = S();
    if (!s.open) return;
    std::error_code ec;
    fs::current_path(s.before, ec);
    Unlock(s);
    s.open = false, s.info = {}, s.root.clear(), s.saved.clear(), s.before.clear();
}

bool Project::IsOpen() {
    return S().open;
}

const ProjectInfo& Project::Info() {
    return S().info;
}

fs::path Project::Root() {
    return S().root;
}

fs::path Project::SavedDir() {
    return S().saved;
}

fs::path EngineRoot() {
    static const fs::path root = [] {
        std::error_code ec;
        const fs::path  here = fs::current_path(ec);
        if (fs::exists(here / "assets" / "shaders", ec)) return here;
        for (const fs::path& dir : {ProgramDir(), ProgramDir().parent_path()})  // (builds put the program in a folder per configuration)
            if (fs::exists(dir / "assets" / "shaders", ec)) return dir;
        return here;
    }();
    return root;
}

fs::path ResolveAsset(const fs::path& path) {
    std::error_code ec;
    if (path.is_absolute() || fs::exists(path, ec)) return path;
    const fs::path engine = (EngineRoot() / path).lexically_normal();
    return fs::exists(engine, ec) ? engine : path;
}

}  // namespace se
