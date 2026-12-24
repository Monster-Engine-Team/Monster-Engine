#pragma once
/**
 * ExportedGame.h - the project file of an exported game: the project's own, and in it that the
 * folder is an export and where the game's code is. The editor writes it, the player reads it.
 */
#include <filesystem>
#include <string>

namespace mst {

struct ExportedGame {
    std::string code;  // the DLL's name; empty for a game without code of its own
};

// `project` is the file of the project that is exported.
bool WriteExportedGame(const std::filesystem::path& project, const std::filesystem::path& folder,
                       const ExportedGame& game, std::string* error);

// False if `folder` does not hold an exported game.
bool ReadExportedGame(const std::filesystem::path& folder, ExportedGame& game);

}  // namespace mst
