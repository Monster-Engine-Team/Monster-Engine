#pragma once
/**
 * BuiltGame.h - the project file of a built game: the project's own, and in it that the
 * folder is a build and where the game's code is. The editor writes it, the player reads it.
 */
#include <filesystem>
#include <string>

namespace mst {

struct BuiltGame {
    std::string code;  // the DLL's name; empty for a game without code of its own
};

// `project` is the file of the project that is built.
bool WriteBuiltGame(const std::filesystem::path& project, const std::filesystem::path& folder,
                    const BuiltGame& game, std::string* error);

// False if `folder` does not hold a built game.
bool ReadBuiltGame(const std::filesystem::path& folder, BuiltGame& game);

}  // namespace mst
