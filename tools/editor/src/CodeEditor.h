#pragma once
/**
 * CodeEditor.h - the program that the project's C++ is written in: VS Code if it is there, or the
 * one the user chose. With VS Code the project gets a .vscode folder, so that completion and "go to
 * definition" know the engine without any setup.
 */
#include <filesystem>
#include <string>

namespace mst {

struct CodePlace {
    std::filesystem::path file;  // empty: not found
    int                   line = 0;
};

// Where the class of one of the project's components is written, by its registered name.
CodePlace FindComponentCode(const std::string& component);

// Opens the project, and a file of it. Logs what goes wrong.
bool OpenCode(const CodePlace& place = {});

std::filesystem::path CodeEditor();      // empty: none found and none chosen
std::string           CodeEditorName();  // "VS Code"
void                  SetCodeEditor(const std::filesystem::path& program);  // empty: find VS Code

}  // namespace mst
