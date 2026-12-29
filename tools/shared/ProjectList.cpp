#include "ProjectList.h"

#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

#include "Platform.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path File() {
    return UserDataFolder() / "projects.json";
}

bool Same(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return a.lexically_normal() == b.lexically_normal() || fs::equivalent(a, b, ec);
}

}  // namespace

ProjectList ProjectList::Load() {
    ProjectList       list;
    std::stringstream text;
    text << std::ifstream(File(), std::ios::binary).rdbuf();
    rapidjson::Document doc;
    doc.Parse(text.str().c_str());
    if (doc.HasParseError() || !doc.IsObject()) return list;
    if (const auto it = doc.FindMember("location"); it != doc.MemberEnd() && it->value.IsString())
        list.location = FromUtf8(it->value.GetString());
    if (const auto it = doc.FindMember("projects"); it != doc.MemberEnd() && it->value.IsArray())
        for (const auto& one : it->value.GetArray()) {
            if (!one.IsObject() || !one.HasMember("folder") || !one["folder"].IsString()) continue;
            const auto opened = one.FindMember("opened");
            list.projects.push_back({FromUtf8(one["folder"].GetString()),
                                     opened != one.MemberEnd() && opened->value.IsInt64()
                                         ? opened->value.GetInt64()
                                         : 0});
        }
    std::stable_sort(list.projects.begin(), list.projects.end(),
                     [](const auto& a, const auto& b) { return a.opened > b.opened; });
    return list;
}

bool ProjectList::Save() const {
    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    w.StartObject();
    w.Key("location"), w.String(ToUtf8(location).c_str());
    w.Key("projects"), w.StartArray();
    for (const auto& project : projects) {
        w.StartObject();
        w.Key("folder"), w.String(ToUtf8(project.folder).c_str());
        w.Key("opened"), w.Int64(project.opened);
        w.EndObject();
    }
    w.EndArray(), w.EndObject();

    // Written beside and renamed: the hub and an editor may do this at once.
    std::error_code ec;
    fs::create_directories(File().parent_path(), ec);
    fs::path part = File();
    part += ".new";
    std::ofstream out(part, std::ios::binary);
    out << json.GetString() << '\n';
    out.close();
    if (!out) return false;
    fs::rename(part, File(), ec);
    return !ec;
}

void ProjectList::Opened(const fs::path& folder) {
    Remove(folder);
    projects.insert(projects.begin(), {folder, static_cast<int64_t>(std::time(nullptr))});
}

void ProjectList::Remove(const fs::path& folder) {
    std::erase_if(projects, [&](const KnownProject& one) { return Same(one.folder, folder); });
}

fs::path ThumbnailOf(const fs::path& project) {
    return project / "saved" / "thumbnail.png";
}

bool OlderVersion(const std::string& a, const std::string& b) {
    const auto numbers = [](const std::string& text) {
        std::array<int, 3> n{};
        std::sscanf(text.c_str(), "%d.%d.%d", &n[0], &n[1], &n[2]);
        return n;
    };
    return numbers(a) < numbers(b);
}

}  // namespace mst
