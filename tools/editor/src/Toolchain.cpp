#include "Toolchain.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "EngineFolder.h"
#include "Platform.h"
#include "engine/core/Build.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

constexpr const char* kNoCompiler =
    "This computer has no C++ compiler for the game code. Run the Monster Engine installer again "
    "and leave \"C++ compiler\" checked";

// What vswhere, a part of every Visual Studio 2022, says of the ones that have CMake.
std::vector<fs::path> VisualStudios() {
    const char* programs = std::getenv("ProgramFiles(x86)");
    if (!programs) return {};
    const fs::path where =
        fs::path(programs) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
    std::error_code ec;
    Command         command;
    if (!fs::exists(where, ec) ||
        !command.Start({ToUtf8(where), "-nologo", "-utf8", "-products", "*", "-version",
                        "[17.0,18.0)", "-requires",
                        "Microsoft.VisualStudio.Component.VC.CMake.Project", "-property",
                        "installationPath"},
                       ProgramFolder()))
        return {};
    while (command.Running()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::vector<fs::path> out;
    for (auto line : command.TakeLines()) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) out.push_back(FromUtf8(line));
    }
    return out;
}

// "v143,version=14.44" -> "14.44"
std::string CompilerVersion() {
    const std::string toolset = MST_TOOLSET;
    const size_t      at      = toolset.find("version=");
    return at == std::string::npos ? "" : toolset.substr(at + 8);
}

bool HasCompiler(const fs::path& studio) {
    std::error_code ec;
    for (fs::directory_iterator it(studio / "VC" / "Tools" / "MSVC", ec), end; !ec && it != end;
         it.increment(ec))
        if (it->path().filename().string().starts_with(CompilerVersion())) return true;
    return false;
}

fs::path BuildFolder(const fs::path& project) {
    return project / "saved" / "build";
}

fs::path MarkFile(const fs::path& project) {
    return BuildFolder(project) / "engine.txt";
}

std::string Mark(const fs::path& project, const Toolchain& tools) {
    std::error_code ec;
    return std::string(se::BuildName()) + "\n" + ToUtf8(tools.sdk) + "\n" +
           ToUtf8(tools.visualStudio) + "\n" + ToUtf8(fs::weakly_canonical(project, ec)) + "\n";
}

}  // namespace

bool FindToolchain(Toolchain& out, std::string* error) {
    if (!Installed()) {
        out = {FromUtf8(MST_CMAKE), FromUtf8(MST_SDK), {}};
        return true;
    }
    static Toolchain found;  // (looked for again until there is one: it may be installed meanwhile)
    if (found.cmake.empty()) {
        std::error_code ec;
        for (const auto& studio : VisualStudios()) {
            const fs::path cmake =
                studio / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe";
            if (!HasCompiler(studio) || !fs::exists(cmake, ec)) continue;
            found = {cmake, ProgramFolder() / "sdk", studio};
            break;
        }
    }
    out = found;
    if (!found.cmake.empty()) return true;
    if (error) *error = kNoCompiler;
    return false;
}

bool StaleBuild(const fs::path& project) {
    Toolchain tools;
    if (!Installed() || !FindToolchain(tools)) return false;
    std::stringstream there;
    there << std::ifstream(MarkFile(project), std::ios::binary).rdbuf();
    return there.str() != Mark(project, tools);
}

bool RenewBuild(const fs::path& project, const Toolchain& tools, std::string* error) {
    if (!StaleBuild(project)) return true;
    std::error_code ec;
    fs::remove_all(BuildFolder(project), ec);
    if (ec) {
        if (error) *error = "cannot empty " + ToUtf8(BuildFolder(project)) + ": " + ec.message();
        return false;
    }
    fs::create_directories(BuildFolder(project), ec);
    std::ofstream out(MarkFile(project), std::ios::binary);
    out << Mark(project, tools);
    return true;
}

}  // namespace mst
