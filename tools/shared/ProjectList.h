#pragma once
/**
 * ProjectList.h - the projects this user has opened, for the hub: a file in UserDataFolder, written
 * by the hub and by the editor.
 */
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mst {

struct KnownProject {
    std::filesystem::path folder;
    int64_t               opened = 0;  // seconds since 1970
};

struct ProjectList {
    std::vector<KnownProject> projects;  // the last opened first
    std::filesystem::path     location;  // where the last new project was made

    static ProjectList Load();
    bool               Save() const;

    void Opened(const std::filesystem::path& folder);  // now: added if it is new
    void Remove(const std::filesystem::path& folder);  // from the list; the files stay
};

// The picture of a project in the hub, written by the editor when a scene is saved.
std::filesystem::path ThumbnailOf(const std::filesystem::path& project);

// "0.1.1" is older than "0.2.0-dev"
bool OlderVersion(const std::string& a, const std::string& b);

}  // namespace mst
