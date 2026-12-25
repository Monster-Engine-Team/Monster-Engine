#include "CodeEditor.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <vector>

#include "Platform.h"
#include "Toolchain.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

// The first line of the files this program writes. Without it a file is the user's.
constexpr const char* kOurs =
    "// Written by the Monster Engine editor. Without this line it leaves the file alone.";

std::string ReadText(const fs::path& path) {
    std::ifstream     in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

fs::path ChoiceFile() {
    return UserDataFolder() / "code_editor.txt";
}

fs::path FindVSCode() {
    const auto variable = [](const char* name) {
        const char* value = std::getenv(name);
        return std::string(value ? value : "");
    };
    std::vector<fs::path> places;
    if (const auto local = variable("LOCALAPPDATA"); !local.empty())
        places.push_back(fs::path(local) / "Programs" / "Microsoft VS Code" / "Code.exe");
    if (const auto programs = variable("ProgramFiles"); !programs.empty())
        places.push_back(fs::path(programs) / "Microsoft VS Code" / "Code.exe");
    // (Installed elsewhere, its bin folder is in PATH.)
    std::stringstream path(variable("PATH"));
    for (std::string folder; std::getline(path, folder, ';');)
        if (!folder.empty() && fs::path(folder).filename() == "bin")
            places.push_back(fs::path(folder).parent_path() / "Code.exe");
    std::error_code ec;
    for (const auto& place : places)
        if (fs::exists(place, ec)) return place;
    return {};
}

std::string NameOf(const fs::path& program) {
    std::string name = ToUtf8(program.stem());
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

// VS Code and what is made from it: the same options, the same .vscode folder.
bool LikeVSCode(const fs::path& program) {
    const std::string name = NameOf(program);
    return name.starts_with("code") || name == "cursor" || name == "vscodium" || name == "windsurf";
}

std::string Quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + '"';
}

// A list that the engine's build wrote for its games, sdk/MonsterEngine-<config>.cmake.
std::vector<std::string> SdkList(const std::string& sdk, const fs::path& folder,
                                 const std::string& name) {
    const std::string start = "set(MONSTER_" + name + "_" MST_CONFIG " [==[";
    const size_t      from  = sdk.find(start);
    if (from == std::string::npos) return {};
    const size_t             at = from + start.size();
    std::stringstream        items(sdk.substr(at, sdk.find("]==]", at) - at));
    std::vector<std::string> out;
    for (std::string item; std::getline(items, item, ';');) {
        // (As MonsterEngine.cmake does: an installed engine's lists start at its own folder.)
        if (item.starts_with("@SDK@")) item = ToUtf8(folder) + item.substr(5);
        if (!item.empty() && std::find(out.begin(), out.end(), item) == out.end())
            out.push_back(item);
    }
    return out;
}

void WriteOurs(const fs::path& path, const std::string& text) {
    std::error_code   ec;
    const std::string whole = std::string(kOurs) + "\n" + text;
    if (fs::exists(path, ec)) {
        const std::string there = ReadText(path);
        if (!there.starts_with(kOurs) || there == whole) return;
    }
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    out << whole;
    if (!out) SE_LOG_WARN("Cannot write {}", ToUtf8(path));
}

// What the C++ extension needs to know of the engine, and the CMake one to build as we do.
void SetUpVSCode() {
    Toolchain   tools;
    std::string error;
    if (!FindToolchain(tools, &error)) {
        SE_LOG_WARN("{}", error);
        return;
    }
    const fs::path    engine   = tools.sdk.generic_wstring();
    const std::string sdk      = ReadText(engine / "MonsterEngine-" MST_CONFIG ".cmake");
    const auto        includes = SdkList(sdk, engine, "INCLUDES");
    if (includes.empty()) {
        SE_LOG_WARN("The engine's headers are not known to VS Code: {} is missing",
                    ToUtf8(engine));
        return;
    }
    const auto list = [](const std::vector<std::string>& items) {
        std::string out;
        for (const auto& item : items)
            out += (out.empty() ? "" : ",\n") + ("        " + Quoted(item));
        return out;
    };
    std::vector<std::string> folders{"${workspaceFolder}/src"};
    folders.insert(folders.end(), includes.begin(), includes.end());
    auto defines = SdkList(sdk, engine, "DEFINITIONS");
    defines.insert(defines.end(), {"_DLL", "_MT", "_WINDLL"});
    const bool debug = std::string(MST_CONFIG) == "Debug";
    defines.push_back(debug ? "_DEBUG" : "NDEBUG");
    std::string     header;  // (every file of the game is compiled with it)
    std::error_code ec;
    for (const auto& folder : includes)
        if (header.empty() && fs::exists(FromUtf8(folder) / "se_pch.h", ec))
            header = folder + "/se_pch.h";

    const fs::path    folder = se::Project::Root() / ".vscode";
    const std::string studio = ToUtf8(fs::path(tools.visualStudio.generic_wstring()));
    WriteOurs(folder / "c_cpp_properties.json",
              "{\n  \"version\": 4,\n  \"configurations\": [\n    {\n"
              "      \"name\": \"Monster Engine\",\n"
              "      \"intelliSenseMode\": \"windows-msvc-x64\",\n"
              "      \"cppStandard\": \"c++23\",\n"
              "      \"includePath\": [\n" +
                  list(folders) +
                  "\n      ],\n"
                  "      \"forcedInclude\": [" +
                  (header.empty() ? "" : Quoted(header)) +
                  "],\n"
                  "      \"defines\": [\n" +
                  list(defines) +
                  "\n      ]\n"
                  "    }\n  ]\n}\n");
    WriteOurs(folder / "settings.json",
              "{\n  \"cmake.configureOnOpen\": false,\n"
              "  \"cmake.buildDirectory\": \"${workspaceFolder}/saved/build\",\n"
              "  \"cmake.generator\": " +
                  Quoted(MST_GENERATOR) +
                  ",\n"
                  "  \"cmake.platform\": " +
                  Quoted(MST_PLATFORM) +
                  ",\n"
                  "  \"cmake.toolset\": " +
                  Quoted(MST_TOOLSET) +
                  ",\n" +
                  (studio.empty() ? ""
                                  : "  \"cmake.cmakePath\": " + Quoted(ToUtf8(tools.cmake)) +
                                        ",\n") +
                  "  \"cmake.configureSettings\": { \"MONSTER_ENGINE\": " +
                  Quoted(ToUtf8(engine)) +
                  (studio.empty() ? "" : ", \"CMAKE_GENERATOR_INSTANCE\": " + Quoted(studio)) +
                  " },\n"
                  "  \"search.exclude\": { \"saved/**\": true }\n}\n");
    WriteOurs(folder / "extensions.json",
              "{\n  \"recommendations\": [\"ms-vscode.cpptools\"]\n}\n");
}

int LineAt(const std::string& text, size_t at) {
    return 1 + static_cast<int>(std::count(text.begin(), text.begin() + at, '\n'));
}

}  // namespace

CodePlace FindComponentCode(const std::string& component) {
    struct Source {
        fs::path    path;
        std::string text;
    };
    std::vector<Source> sources;
    std::error_code     ec;
    for (fs::recursive_directory_iterator it(se::Project::Root() / "src", ec), end;
         !ec && it != end; it.increment(ec)) {
        const auto extension = it->path().extension();
        if (extension == ".h" || extension == ".hpp" || extension == ".cpp" || extension == ".inl")
            sources.push_back({it->path(), ReadText(it->path())});
    }

    // Register<game::Spin>("Spin") tells the class; then where the class has its body.
    CodePlace        place;
    std::string      type;
    const std::regex registered("Register\\s*<\\s*([\\w:]+)\\s*>\\s*\\(\\s*\"" + component + "\"");
    std::smatch      match;
    for (const auto& source : sources) {
        if (!std::regex_search(source.text, match, registered)) continue;
        place = {source.path, LineAt(source.text, match.position())};
        type  = match[1];
        type  = type.substr(type.rfind(':') + 1);  // (npos + 1 is 0)
        break;
    }
    if (type.empty()) return place;
    const std::regex body("\\b(class|struct)\\s+" + type + "\\b[^;{()]*\\{");
    for (const auto& source : sources)
        if (std::regex_search(source.text, match, body))
            return {source.path, LineAt(source.text, match.position())};
    return place;
}

fs::path CodeEditor() {
    static fs::path found = FindVSCode();
    std::error_code ec;
    std::string     chosen = ReadText(ChoiceFile());
    while (!chosen.empty() && (chosen.back() == '\n' || chosen.back() == '\r')) chosen.pop_back();
    if (!chosen.empty() && fs::exists(FromUtf8(chosen), ec)) return FromUtf8(chosen);
    return found;
}

std::string CodeEditorName() {
    const fs::path program = CodeEditor();
    return program.empty()             ? "none found"
           : NameOf(program) == "code" ? "VS Code"
                                       : ToUtf8(program.stem());
}

void SetCodeEditor(const fs::path& program) {
    std::error_code ec;
    if (program.empty()) {
        fs::remove(ChoiceFile(), ec);
        return;
    }
    fs::create_directories(ChoiceFile().parent_path(), ec);
    std::ofstream out(ChoiceFile(), std::ios::binary);
    out << ToUtf8(program) << "\n";
    if (!out) SE_LOG_ERROR("Cannot write {}", ToUtf8(ChoiceFile()));
}

bool OpenCode(const CodePlace& place) {
    const fs::path program = CodeEditor();
    if (program.empty()) {
        SE_LOG_ERROR(
            "No code editor found. Install VS Code, or choose one in Tools > Code editor.");
        return false;
    }
    const std::string root = ToUtf8(fs::absolute(se::Project::Root()));
    const std::string file = place.file.empty() ? "" : ToUtf8(fs::absolute(place.file));
    const std::string line = std::to_string(std::max(place.line, 1));
    const std::string name = NameOf(program);

    std::vector<std::string> args;
    if (LikeVSCode(program)) {
        SetUpVSCode();
        args = {root};
        if (!file.empty()) args.insert(args.end(), {"--goto", file + ":" + line});
    } else if (name.starts_with("clion")) {
        args = {root};
        if (!file.empty()) args.insert(args.end(), {"--line", line, file});
    } else if (name == "devenv") {
        // (Visual Studio opens the solution that the build made.)
        const fs::path solution =
            se::Project::SavedDir() / "build" / (se::Project::Info().name + ".sln");
        std::error_code ec;
        if (!file.empty())
            args = {"/edit", file};
        else
            args = {fs::exists(solution, ec) ? ToUtf8(fs::absolute(solution)) : root};
    } else {
        args = {file.empty() ? root : file};
    }
#ifdef _WIN32
    // (Started from a program made with Electron, as VS Code is, it would run as plain Node.)
    _putenv_s("ELECTRON_RUN_AS_NODE", "");
#endif
    std::string error;
    if (StartProgram(program, args, &error)) return true;
    SE_LOG_ERROR("Cannot open {}: {}", ToUtf8(program), error);
    return false;
}

}  // namespace mst
