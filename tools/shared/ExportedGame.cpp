#include "ExportedGame.h"

#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <fstream>
#include <sstream>

#include "Platform.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

bool Parse(const fs::path& file, rapidjson::Document& doc) {
    std::stringstream text;
    text << std::ifstream(file, std::ios::binary).rdbuf();
    doc.Parse(text.str().c_str());
    return !doc.HasParseError() && doc.IsObject();
}

}  // namespace

bool WriteExportedGame(const fs::path& project, const fs::path& folder, const ExportedGame& game,
                       std::string* error) {
    rapidjson::Document doc;
    if (!Parse(project, doc)) {
        if (error) *error = "cannot read " + ToUtf8(project);
        return false;
    }
    auto& memory = doc.GetAllocator();
    for (const char* key : {"exported", "code"}) doc.RemoveMember(key);
    doc.AddMember("exported", true, memory);
    doc.AddMember("code", rapidjson::Value(game.code.c_str(), memory), memory);

    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    doc.Accept(w);
    const fs::path file = folder / project.filename();
    std::ofstream  out(file, std::ios::binary);
    out << json.GetString() << '\n';
    out.close();
    if (!out && error) *error = "cannot write " + ToUtf8(file);
    return static_cast<bool>(out);
}

bool ReadExportedGame(const fs::path& folder, ExportedGame& game) {
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".mstproj") continue;
        rapidjson::Document doc;
        if (!Parse(it->path(), doc)) continue;
        const auto exported = doc.FindMember("exported");
        if (exported == doc.MemberEnd() || !exported->value.IsTrue()) continue;
        const auto code = doc.FindMember("code");
        game.code = code != doc.MemberEnd() && code->value.IsString() ? code->value.GetString()
                                                                      : std::string();
        return true;
    }
    return false;
}

}  // namespace mst
