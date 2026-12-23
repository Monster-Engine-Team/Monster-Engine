#include "Remote.h"

#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <fstream>

#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <process.h>
#endif

namespace fs = std::filesystem;

namespace mst {
namespace {

fs::path OffFile() {
    return UserDataFolder() / "mcp-off";
}

std::string Base64(const std::string& data) {
    static const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string        out;
    out.reserve(data.size() * 4 / 3 + 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        unsigned  bits = 0;
        const int have = static_cast<int>(std::min<size_t>(3, data.size() - i));
        for (int k = 0; k < 3; ++k)
            bits = bits << 8 | (k < have ? static_cast<unsigned char>(data[i + k]) : 0u);
        for (int k = 0; k < 4; ++k) out += k <= have ? letters[bits >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}

}  // namespace

bool Remote::Wanted() {
    std::error_code ec;
    return !fs::exists(OffFile(), ec);
}

void Remote::Want(bool on) {
    std::error_code ec;
    if (on) {
        fs::remove(OffFile(), ec);
    } else {
        fs::create_directories(OffFile().parent_path(), ec);
        std::ofstream(OffFile()) << "MCP server turned off in the editor's Tools menu\n";
    }
}

std::string Remote::Setup() {
    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    w.StartObject(), w.Key("mcpServers"), w.StartObject(), w.Key("monster-engine"), w.StartObject();
    w.Key("command"), w.String(ToUtf8(ProgramFolder() / "monster_mcp.exe").c_str());
    w.Key("args"), w.StartArray();
    w.String("--project"), w.String(ToUtf8(se::Project::Root()).c_str());
    w.EndArray(), w.EndObject(), w.EndObject(), w.EndObject();
    return json.GetString();
}

void Remote::Start() {
#ifdef _WIN32
    const HWND  window = glfwGetWin32Window(se::Application::Get().GetWindow().GetNativeWindow());
    std::string error;
    const bool  started = server_.Start(
        "monster-editor-" + std::to_string(_getpid()),
        [this, window](int client, std::string line) {
            {
                std::scoped_lock hold(lock_);
                inbox_.push_back({client, std::move(line)});
            }
            // A minimized program draws no frames, and it is between them that requests are met.
            if (IsIconic(window)) ShowWindowAsync(window, SW_SHOWNOACTIVATE);
        },
        &error);
    if (!started) SE_LOG_WARN("The MCP server cannot start: {}", error);
#endif
}

void Remote::Stop() {
    server_.Stop();
    waiting_.clear();
    inbox_.clear();
}

void Remote::Update() {
    std::vector<Request> requests;
    {
        std::scoped_lock hold(lock_);
        requests.swap(inbox_);
    }
    for (size_t i = 0; i < waiting_.size();) {
        if (const auto result = tools_.Ready(waiting_[i].later)) {
            Answer(waiting_[i].client, waiting_[i].id, *result);
            waiting_.erase(waiting_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    for (const auto& request : requests) Handle(request);
}

void Remote::Handle(const Request& request) {
    rapidjson::Document doc;
    doc.Parse(request.line.c_str(), request.line.size());
    if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("id") || !doc.HasMember("tool") ||
        !doc["tool"].IsString())
        return;
    rapidjson::StringBuffer                    id;
    rapidjson::Writer<rapidjson::StringBuffer> w(id);
    doc["id"].Accept(w);
    static const rapidjson::Value none(rapidjson::kObjectType);
    const auto                    given = doc.FindMember("arguments");
    RemoteTools::Later            later;
    const auto                    result =
        tools_.Run(doc["tool"].GetString(), given == doc.MemberEnd() ? none : given->value, later);
    if (later) {
        waiting_.push_back({request.client, id.GetString(), std::move(later)});
    } else {
        Answer(request.client, id.GetString(), result);
    }
}

void Remote::Answer(int client, const std::string& id, const RemoteTools::Result& result) {
    rapidjson::StringBuffer                    json;
    rapidjson::Writer<rapidjson::StringBuffer> w(json);
    w.StartObject();
    w.Key("id"), w.RawValue(id.data(), id.size(), rapidjson::kNumberType);
    w.Key("result"), w.StartObject(), w.Key("content"), w.StartArray();
    if (!result.png.empty()) {
        const std::string data = Base64(result.png);
        w.StartObject();
        w.Key("type"), w.String("image");
        w.Key("data"), w.String(data.data(), static_cast<rapidjson::SizeType>(data.size()));
        w.Key("mimeType"), w.String("image/png");
        w.EndObject();
    }
    if (!result.text.empty() || result.png.empty()) {
        w.StartObject();
        w.Key("type"), w.String("text");
        w.Key("text"),
            w.String(result.text.data(), static_cast<rapidjson::SizeType>(result.text.size()));
        w.EndObject();
    }
    w.EndArray();
    w.Key("isError"), w.Bool(result.failed);
    w.EndObject(), w.EndObject();
    server_.Send(client, json.GetString());
}

}  // namespace mst
