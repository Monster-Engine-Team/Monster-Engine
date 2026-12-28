#pragma once
/**
 * Update.h - finds a newer release of the engine on GitHub, downloads its installer, checks it and
 * runs it. The network is used from other threads: nothing here waits for it.
 */
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mst {

struct Release {
    std::string version, notes;
    std::string installer, hash;  // addresses; the second has the SHA-256 of the first
    uint64_t    size = 0;         // the installer's, in bytes
};

class Updater {
   public:
    enum class Step {
        Idle,
        Checking,
        Downloading,
        Ready,  // downloaded, and as it was published
        Failed  // `problem` tells why
    };

    void Check();     // for a release newer than this program
    void Download();  // the installer of the one found
    void Cancel();
    // Runs the installer, which ends this program, writes over it and opens it again.
    bool Install();

    void  Poll();  // once a frame: takes what the threads have made
    float Progress() const;

    Step                   step = Step::Idle;
    std::optional<Release> found;
    std::string            problem;

   private:
    struct Job;
    void                 Start(bool download);
    std::shared_ptr<Job> job_;
};

// The user's setting: look for a release when the hub starts.
bool ChecksForUpdates();
void SetChecksForUpdates(bool on);

// The version of an update that was started and did not end, told once. Without one, what the last
// update downloaded is deleted.
std::string UnfinishedUpdate();
std::string UpdateLog();  // the installer's

// The projects open in this engine's editors. An update waits for them: they may be unsaved.
std::vector<std::string> OpenEditors();

}  // namespace mst
