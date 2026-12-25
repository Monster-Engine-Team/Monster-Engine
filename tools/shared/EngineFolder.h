#pragma once
/**
 * EngineFolder.h - where the engine's sdk/, docs/ and headers are: beside the programs once the
 * installer put them there (scripts/make_installer.ps1), or in the repository they were built from.
 */
#include <filesystem>

#include "Platform.h"

namespace mst {

inline bool Installed() {
    std::error_code ec;
    return std::filesystem::exists(ProgramFolder() / "sdk" / "MonsterEngine.cmake", ec);
}

// Holds docs/ and engine/include/.
inline std::filesystem::path EngineFolder() {
    return Installed() ? ProgramFolder() : std::filesystem::path(MST_ENGINE_SOURCE);
}

}  // namespace mst
