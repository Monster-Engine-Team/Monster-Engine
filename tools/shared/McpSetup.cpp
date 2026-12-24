#include "McpSetup.h"

#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include "Platform.h"

namespace mst {

std::string McpSetup(const std::filesystem::path& project) {
    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    w.StartObject(), w.Key("mcpServers"), w.StartObject(), w.Key("monster-engine"), w.StartObject();
    w.Key("command"), w.String(ToUtf8(ProgramFolder() / "monster_mcp.exe").c_str());
    w.Key("args"), w.StartArray();
    if (!project.empty()) w.String("--project"), w.String(ToUtf8(project).c_str());
    w.EndArray(), w.EndObject(), w.EndObject(), w.EndObject();
    return json.GetString();
}

}  // namespace mst
