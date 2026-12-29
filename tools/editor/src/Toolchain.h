#pragma once
/**
 * Toolchain.h - what compiles a project's code: CMake, Visual Studio's compiler and the engine's
 * sdk/. In an engine built here, the ones it was built with; in an installed one, those of this
 * computer.
 */
#include <filesystem>
#include <string>

namespace mst {

struct Toolchain {
    std::filesystem::path cmake;
    std::filesystem::path sdk;
    std::filesystem::path visualStudio;  // empty: CMake chooses
};

// False, with the reason, when this computer has no compiler for the engine.
bool FindToolchain(Toolchain& out, std::string* error = nullptr);

// An installed engine only: the build folder was made by another engine or compiler, or for a
// project in another folder. Its files' times do not tell, so it has to be made again.
bool StaleBuild(const std::filesystem::path& project);
// Empties a stale build folder and marks it as this engine's.
bool RenewBuild(const std::filesystem::path& project, const Toolchain& tools, std::string* error);

}  // namespace mst
