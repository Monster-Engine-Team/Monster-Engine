#pragma once
/**
 * Platform.h - what the tools ask the system for: file dialogs, other programs, the file manager.
 */
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace mst {

struct FileKind {
    std::string name;        // "Models"
    std::string extensions;  // ".fbx .gltf"
};

// The system's dialogs. Empty when the user cancels. `start` is the folder they open in.
std::filesystem::path PickFolder(const std::string& title, const std::filesystem::path& start);
std::vector<std::filesystem::path> PickFiles(const std::string& title, const FileKind& kind,
                                             const std::filesystem::path& start);
std::filesystem::path              PickSaveFile(const std::string& title, const FileKind& kind,
                                                const std::filesystem::path& start, const std::string& name);

// Shows a file or folder in the file manager.
void ShowInFolder(const std::filesystem::path& path);
bool MoveToTrash(const std::filesystem::path& path);

// Plays a .wav file in the background, in place of the one that plays.
bool PlayWav(const std::filesystem::path& file);
// The same with samples in memory, their channels interleaved.
bool PlaySamples(std::span<const int16_t> samples, int channels, int rate);
void StopWav();

// A message in a window of its own, for a program that has none yet.
void ShowError(const std::string& title, const std::string& text);

// Closes the console that the system opened for this program alone, as from a shortcut. One it was
// started from stays.
void CloseOwnConsole();

// Starts a program that lives on by itself.
bool StartProgram(const std::filesystem::path& program, const std::vector<std::string>& args,
                  std::string* error = nullptr);

std::filesystem::path ProgramFolder();    // this program's
std::filesystem::path UserDataFolder();   // the engine's, for this user
std::filesystem::path DocumentsFolder();  // the user's
std::string           SystemLanguage();   // "en", "pt"

// A command run in the background, without a window, its output read line by line.
class Command {
   public:
    Command();
    ~Command();  // stops it

    bool Start(const std::vector<std::string>& args, const std::filesystem::path& folder,
               std::string* error = nullptr);
    bool Running() const;
    void Stop();

    std::vector<std::string> TakeLines();       // those since the last call
    int                      ExitCode() const;  // once it no longer runs

   private:
    struct State;
    std::shared_ptr<State> state_;
};

std::string           ToUtf8(const std::filesystem::path& path);
std::filesystem::path FromUtf8(const std::string& text);

}  // namespace mst
