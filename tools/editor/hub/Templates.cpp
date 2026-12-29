#include "Templates.h"

#include <rapidjson/document.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "Platform.h"
#include "ProjectList.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

std::string ReadText(const fs::path& file) {
    std::stringstream text;
    text << std::ifstream(file, std::ios::binary).rdbuf();
    return text.str();
}

fs::path TemplatesFolder() {
    return se::EngineRoot() / "templates";
}

// Throws fs::filesystem_error.
void CopyWithName(const fs::path& from, const fs::path& to, const std::string& name) {
    if (!fs::exists(from)) return;
    for (const auto& entry : fs::recursive_directory_iterator(from)) {
        const fs::path target = to / fs::relative(entry.path(), from);
        if (entry.is_directory()) {
            fs::create_directories(target);
            continue;
        }
        fs::create_directories(target.parent_path());
        std::string       text = ReadText(entry.path());
        const std::string mark = "@PROJECT@";
        for (size_t at = 0; (at = text.find(mark, at)) != std::string::npos; at += name.size())
            text.replace(at, mark.size(), name);
        std::ofstream out(target, std::ios::binary);
        out << text;
        out.close();
        if (!out)
            throw fs::filesystem_error("cannot write", target,
                                       std::make_error_code(std::errc::io_error));
    }
}

}  // namespace

std::vector<Template> LoadTemplates() {
    std::vector<Template> all;
    std::error_code       ec;
    for (fs::directory_iterator it(TemplatesFolder(), ec), end; !ec && it != end;
         it.increment(ec)) {
        const fs::path file = it->path() / "template.json";
        if (!fs::exists(file)) continue;
        rapidjson::Document doc;
        doc.Parse(ReadText(file).c_str());
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("name") ||
            !doc["name"].IsString()) {
            SE_LOG_ERROR("Cannot read {}", ToUtf8(file));
            continue;
        }
        Template one;
        one.folder = it->path();
        one.name   = doc["name"].GetString();
        if (doc.HasMember("about") && doc["about"].IsString()) one.about = doc["about"].GetString();
        if (doc.HasMember("order") && doc["order"].IsInt()) one.order = doc["order"].GetInt();
        if (doc.HasMember("assets") && doc["assets"].IsArray())
            for (const auto& asset : doc["assets"].GetArray())
                if (asset.IsString()) one.assets.emplace_back(asset.GetString());
        all.push_back(std::move(one));
    }
    std::sort(all.begin(), all.end(),
              [](const auto& a, const auto& b) { return a.order < b.order; });
    return all;
}

std::string WrongName(const std::string& name) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto fits   = [&](char c) { return letter(c) || (c >= '0' && c <= '9') || c == '_'; };
    if (name.empty() || !letter(name[0]) || !std::all_of(name.begin(), name.end(), fits))
        return "Start with a letter. Use only letters, numbers and _.";
    return {};
}

bool CreateProject(const Template& from, const std::string& name, const fs::path& location,
                   fs::path& made, std::string* error) {
    const fs::path  folder = location / name;
    std::error_code ec;
    const bool      existed = fs::exists(folder, ec);
    if (existed && !fs::is_empty(folder, ec)) {
        *error = "The folder is not empty: " + ToUtf8(folder);
        return false;
    }
    bool done = se::Project::Create(folder, {name, "", "assets/scenes/main.mstscene"}, error);
    if (done) {
        try {
            CopyWithName(TemplatesFolder() / "common", folder, name);
            CopyWithName(from.folder / "files", folder, name);
            for (const auto& asset : from.assets) {
                fs::create_directories((folder / asset).parent_path());
                fs::copy(se::EngineRoot() / asset, folder / asset, fs::copy_options::recursive);
            }
            if (fs::exists(from.Preview())) {
                fs::create_directories(ThumbnailOf(folder).parent_path());
                fs::copy_file(from.Preview(), ThumbnailOf(folder));
            }
        } catch (const fs::filesystem_error& e) {
            *error = e.what();
            done   = false;
        }
    }
    if (!done && !existed) fs::remove_all(folder, ec);  // (made just above)
    if (done) made = folder;
    return done;
}

}  // namespace mst
