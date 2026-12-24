/**
 * monster_mcp - an MCP (Model Context Protocol) server for the editor. An MCP client starts it and
 * talks to it through its standard input and output, one JSON-RPC message a line; the tools run in
 * an open editor. docs/Mcp.md.
 *
 * It does not use the engine's library: a client may keep it running while the engine is built.
 */
#include <Version.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "Editors.h"
#include "Platform.h"
#include "ProjectList.h"
#include "ToolList.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace fs = std::filesystem;

namespace {

using Json   = rapidjson::Value;
using Buffer = rapidjson::StringBuffer;
using Writer = rapidjson::Writer<Buffer>;

// Since this version a request says all about itself; before it there was a handshake.
constexpr const char* kVersion     = "2026-07-28";
const char* const     kHandshake[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
constexpr const char* kMetaVersion = "io.modelcontextprotocol/protocolVersion";
constexpr const char* kMetaServer  = "io.modelcontextprotocol/serverInfo";

enum Error {
    kParseError         = -32700,
    kInvalidRequest     = -32600,
    kNoMethod           = -32601,
    kInvalidParams      = -32602,
    kUnsupportedVersion = -32022
};

std::mutex g_output;

void Send(const std::string& line) {
    std::scoped_lock hold(g_output);
    std::cout << line << '\n' << std::flush;
}

std::string ToText(const Json& v) {
    Buffer text;
    Writer w(text);
    v.Accept(w);
    return text.GetString();
}

void Raw(Writer& w, const std::string& json) {
    w.RawValue(json.data(), json.size(), rapidjson::kObjectType);
}

const Json* Get(const Json& object, const char* key) {
    if (!object.IsObject()) return nullptr;
    const auto it = object.FindMember(key);
    return it == object.MemberEnd() ? nullptr : &it->value;
}

std::string String(const Json& object, const char* key) {
    const Json* v = Get(object, key);
    return v && v->IsString() ? std::string(v->GetString(), v->GetStringLength()) : std::string();
}

void ServerInfo(Writer& w) {
    w.StartObject();
    w.Key("name"), w.String("monster-engine");
    w.Key("title"), w.String("Monster Engine");
    w.Key("version"), w.String(SIMPLEENGINE_VERSION_STRING);
    w.EndObject();
}

// `fields` writes the members of the result.
template <typename F>
void Reply(const std::string& id, bool handshake, const F& fields) {
    Buffer json;
    Writer w(json);
    w.StartObject();
    w.Key("jsonrpc"), w.String("2.0");
    w.Key("id"), Raw(w, id);
    w.Key("result"), w.StartObject();
    fields(w);
    if (!handshake) {
        w.Key("resultType"), w.String("complete");
        w.Key("_meta"), w.StartObject(), w.Key(kMetaServer), ServerInfo(w), w.EndObject();
    }
    w.EndObject(), w.EndObject();
    Send(json.GetString());
}

void Fail(const std::string& id, int code, const std::string& message,
          const std::string& data = "") {
    Buffer json;
    Writer w(json);
    w.StartObject();
    w.Key("jsonrpc"), w.String("2.0");
    w.Key("id"), Raw(w, id.empty() ? "null" : id);
    w.Key("error"), w.StartObject();
    w.Key("code"), w.Int(code);
    w.Key("message"), w.String(message.c_str());
    if (!data.empty()) w.Key("data"), Raw(w, data);
    w.EndObject(), w.EndObject();
    Send(json.GetString());
}

// How long what does not change may be kept: an hour.
void Lasting(Writer& w) {
    w.Key("ttlMs"), w.Int(3600000);
    w.Key("cacheScope"), w.String("public");
}

// An entity to create holds others: their schema is written once and names itself.
constexpr const char* kEntitySchema =
    R"({"type": "object", "additionalProperties": false, "properties": {
        "name": {"type": "string"},
        "key": {"type": "string", "description": "A name for this request: a field that takes an entity can be \"$key\""},
        "kind": {"type": "string", "description": "Empty, Cube, Sphere, Capsule, Cylinder, Plane, Directional Light, Sky, Camera, Character; of an interface: Canvas, Panel, Text, Image, Button, Slider, Toggle, Input field, Progress bar, List, Grid, Scroll view. A Button has a child Label, its Text. Those of an interface go in the first canvas, made if there is none"},
        "asset": {"type": "string", "description": "A model of the project instead of a kind: assets/models/tree.fbx"},
        "components": {"type": "object", "description": "By the name of the type, the fields to set: {\"Text\": {\"text\": \"Play\"}}", "additionalProperties": {"type": "object"}},
        "children": {"type": "array", "items": {"$ref": "#/$defs/entity"}}}})";

void ListTools(Writer& w) {
    w.Key("tools"), w.StartArray();
    for (const auto& tool : mst::Tools()) {
        w.StartObject();
        w.Key("name"), w.String(tool.name);
        w.Key("title"), w.String(tool.title);
        w.Key("description"), w.String(tool.about);
        w.Key("inputSchema"), w.StartObject();
        w.Key("type"), w.String("object");
        w.Key("additionalProperties"), w.Bool(false);
        // (Read and written again: on one line.)
        rapidjson::Document properties;
        properties.Parse((std::string("{") + tool.arguments + "}").c_str());
        w.Key("properties"), properties.Accept(w);
        if (*tool.required) {
            w.Key("required"), w.StartArray();
            std::istringstream names(tool.required);
            for (std::string name; std::getline(names, name, ',');) w.String(name.c_str());
            w.EndArray();
        }
        if (std::string(tool.arguments).find("#/$defs/entity") != std::string::npos) {
            rapidjson::Document entity;
            entity.Parse(kEntitySchema);
            w.Key("$defs"), w.StartObject(), w.Key("entity"), entity.Accept(w), w.EndObject();
        }
        w.EndObject();
        w.Key("annotations"), w.StartObject();
        w.Key("readOnlyHint"), w.Bool(tool.reads);
        if (!tool.reads) w.Key("destructiveHint"), w.Bool(tool.destructive);
        w.Key("openWorldHint"), w.Bool(false);
        w.EndObject(), w.EndObject();
    }
    w.EndArray();
}

// ---- calls, one after the other in a thread of their own

struct Call {
    std::string id, tool, arguments, progress;  // JSON, except for the tool's name
    bool        handshake = false;
};

class Worker {
   public:
    explicit Worker(fs::path project) : editors_(std::move(project)), thread_([this] { Work(); }) {}
    ~Worker() {
        {
            std::scoped_lock hold(lock_);
            ended_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

    void Add(Call call) {
        {
            std::scoped_lock hold(lock_);
            calls_.push_back(std::move(call));
        }
        wake_.notify_all();
    }
    void Cancel(const std::string& id) {
        std::scoped_lock hold(lock_);
        if (now_ == id) stop_ = true;
        std::erase_if(calls_, [&](const Call& call) { return call.id == id; });
    }

   private:
    // A result with one text, as the editor writes them.
    static std::string Said(const std::string& text, bool failed) {
        Buffer json;
        Writer w(json);
        w.StartObject(), w.Key("content"), w.StartArray(), w.StartObject();
        w.Key("type"), w.String("text"), w.Key("text"), w.String(text.c_str());
        w.EndObject(), w.EndArray(), w.Key("isError"), w.Bool(failed), w.EndObject();
        return json.GetString();
    }

    bool GivenUp() {
        std::scoped_lock hold(lock_);
        return stop_ || ended_;
    }

    void Work() {
        for (;;) {
            Call call;
            {
                std::unique_lock hold(lock_);
                wake_.wait(hold, [&] { return ended_ || !calls_.empty(); });
                if (ended_) return;
                call = std::move(calls_.front());
                calls_.pop_front();
                now_ = call.id, stop_ = false;
            }
            const std::string result = Run(call);
            {
                std::scoped_lock hold(lock_);
                now_.clear();
                if (stop_ || ended_) continue;  // (a cancelled request is not answered)
            }
            rapidjson::Document doc;
            doc.Parse(result.c_str(), result.size());
            Reply(call.id, call.handshake, [&](Writer& w) {
                for (const auto& member : doc.GetObject())
                    w.Key(member.name.GetString()), member.value.Accept(w);
            });
        }
    }

    std::string Run(const Call& call) {
        auto       told    = std::chrono::steady_clock::now();
        int        count   = 0;
        const auto waiting = [&] {
            // A client that asked for it hears that the work goes on, and does not give up.
            const auto now = std::chrono::steady_clock::now();
            if (!call.progress.empty() && now - told > std::chrono::seconds(5)) {
                told = now;
                Send(
                    "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\",\"params\":{"
                    "\"progressToken\":" +
                    call.progress + ",\"progress\":" + std::to_string(++count) + "}}");
            }
            return GivenUp();
        };
        rapidjson::Document arguments;
        arguments.Parse(call.arguments.c_str(), call.arguments.size());
        std::string result, error;
        if (call.tool == "list_projects") return Said(Projects(), false);
        if (call.tool == "open_project" || call.tool == "create_project") {
            fs::path folder = mst::FromUtf8(String(arguments, "folder"));
            if (call.tool == "create_project") {
                if (!Create(arguments, waiting, folder, error)) return Said(error, true);
            } else if (folder.empty()) {
                return Said("'folder' is missing", true);
            }
            if (!editors_.Open(folder, waiting, error)) return Said(error, true);
            return editors_.Run("editor_status", "", 60, waiting, result, error)
                       ? result
                       : Said(error, true);
        }
        const int seconds = call.tool == "compile_game_code" || call.tool == "build_game" ? 1800 : 120;
        if (editors_.Run(call.tool, call.arguments, seconds, waiting, result, error)) return result;
        if (call.tool == "editor_status") return Said(error, false);
        return Said(error, true);
    }

    std::string Projects() {
        std::ostringstream out;
        const auto         open = editors_.All();
        out << "Projects:\n";
        for (const auto& project : mst::ProjectList::Load().projects) {
            const bool there = [&] {
                std::error_code ec;
                return fs::is_directory(project.folder, ec);
            }();
            out << mst::ToUtf8(project.folder) << (there ? "" : "  (not found)");
            for (const auto& one : open) {
                std::error_code ec;
                if (fs::equivalent(mst::FromUtf8(one.folder), project.folder, ec))
                    out << "  (open)";
            }
            out << "\n";
        }
        out << "Templates:\n";
        std::error_code ec;
        for (const fs::path& base : {mst::ProgramFolder(), mst::ProgramFolder().parent_path()})
            for (fs::directory_iterator it(base / "templates", ec), end; !ec && it != end;
                 it.increment(ec)) {
                std::stringstream text;
                text << std::ifstream(it->path() / "template.json", std::ios::binary).rdbuf();
                rapidjson::Document doc;
                doc.Parse(text.str().c_str());
                if (!doc.HasParseError() && !String(doc, "name").empty())
                    out << String(doc, "name") << ": " << String(doc, "about") << "\n";
            }
        return out.str();
    }

    // The hub makes it, without a window.
    template <typename F>
    bool Create(const Json& arguments, const F& waiting, fs::path& folder, std::string& error) {
        std::vector<std::string> args = {mst::ToUtf8(mst::ProgramFolder() / "monster_hub.exe"),
                                         "--new", String(arguments, "name")};
        for (const auto& [key, option] :
             {std::pair("template", "--template"), std::pair("location", "--in")})
            if (const std::string value = String(arguments, key); !value.empty())
                args.insert(args.end(), {option, value});
        mst::Command hub;
        if (!hub.Start(args, mst::ProgramFolder(), &error)) return false;
        std::string all;
        for (bool running = true; running;) {
            running = hub.Running();
            for (const auto& line : hub.TakeLines()) {
                if (line.starts_with("Project: ")) folder = mst::FromUtf8(line.substr(9));
                all += line + "\n";
            }
            if (waiting()) {
                error = "cancelled";
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (hub.ExitCode() == 0 && !folder.empty()) return true;
        error = all.empty() ? "the project cannot be made" : all;
        return false;
    }

    mst::Editors            editors_;
    std::mutex              lock_;
    std::condition_variable wake_;
    std::deque<Call>        calls_;
    std::string             now_;  // the id of the call at work
    bool                    stop_ = false, ended_ = false;
    std::thread             thread_;  // last: it uses the rest
};

void Handle(const Json& message, Worker& worker) {
    const std::string method = String(message, "method");
    const Json*       given  = Get(message, "id");
    const std::string id     = given ? ToText(*given) : "";
    if (method.empty()) {
        // (An answer to something: this server asks nothing.)
        if (!Get(message, "result") && !Get(message, "error"))
            Fail(id, kInvalidRequest, "Invalid request");
        return;
    }
    static const Json none(rapidjson::kObjectType);
    const Json*       params = Get(message, "params");
    if (!params) params = &none;
    if (!given) {
        if (method == "notifications/cancelled")
            if (const Json* which = Get(*params, "requestId")) worker.Cancel(ToText(*which));
        return;
    }
    const Json* meta      = Get(*params, "_meta");
    const Json* version   = meta ? Get(*meta, kMetaVersion) : nullptr;
    const bool  handshake = !version;
    if (version && (!version->IsString() || std::string(version->GetString()) != kVersion)) {
        Fail(id, kUnsupportedVersion, "Unsupported protocol version",
             std::string("{\"supported\":[\"") + kVersion +
                 "\"],\"requested\":" + ToText(*version) + "}");
        return;
    }
    if (method == "server/discover") {
        Reply(id, false, [](Writer& w) {
            w.Key("supportedVersions"), w.StartArray(), w.String(kVersion), w.EndArray();
            w.Key("capabilities"), w.StartObject(), w.Key("tools"), w.StartObject(), w.EndObject(),
                w.EndObject();
            w.Key("instructions"), w.String(mst::kInstructions);
            Lasting(w);
        });
    } else if (method == "initialize") {
        const std::string asked = String(*params, "protocolVersion");
        const char*       use   = kHandshake[0];
        for (const char* one : kHandshake)
            if (asked == one) use = one;
        Reply(id, true, [use](Writer& w) {
            w.Key("protocolVersion"), w.String(use);
            w.Key("capabilities"), w.StartObject(), w.Key("tools"), w.StartObject(), w.EndObject(),
                w.EndObject();
            w.Key("serverInfo"), ServerInfo(w);
            w.Key("instructions"), w.String(mst::kInstructions);
        });
    } else if (method == "ping") {
        Reply(id, true, [](Writer&) {});
    } else if (method == "tools/list") {
        Reply(id, handshake, [handshake](Writer& w) {
            ListTools(w);
            if (!handshake) Lasting(w);
        });
    } else if (method == "tools/call") {
        Call call;
        call.id = id, call.tool = String(*params, "name"), call.handshake = handshake;
        const auto& all = mst::Tools();
        if (std::none_of(all.begin(), all.end(),
                         [&](const auto& tool) { return call.tool == tool.name; })) {
            Fail(id, kInvalidParams, "Unknown tool: " + call.tool);
            return;
        }
        const Json* arguments = Get(*params, "arguments");
        if (arguments && !arguments->IsObject()) {
            Fail(id, kInvalidParams, "'arguments' must be an object");
            return;
        }
        call.arguments = arguments ? ToText(*arguments) : "{}";
        if (const Json* token = meta ? Get(*meta, "progressToken") : nullptr)
            call.progress = ToText(*token);
        worker.Add(std::move(call));
    } else {
        Fail(id, kNoMethod, "Method not found: " + method);
    }
}

}  // namespace

int main(int argc, char** argv) {
    fs::path project;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--project" && i + 1 < argc) {
            project = argv[++i];
        } else {
            std::cerr << "monster_mcp [--project <folder>]\nAn MCP server for the Monster Engine "
                         "editor; an MCP client starts it.\n";
            return arg == "--help" ? 0 : 1;
        }
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Worker worker(project);
    for (std::string line; std::getline(std::cin, line);) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        rapidjson::Document message;
        message.Parse<rapidjson::kParseValidateEncodingFlag>(line.c_str(), line.size());
        if (message.HasParseError()) {
            Fail("", kParseError, "Parse error");
        } else if (message.IsArray()) {
            // (Several at once, as one of the older versions allows.)
            for (const auto& one : message.GetArray()) Handle(one, worker);
        } else {
            Handle(message, worker);
        }
    }
    return 0;
}
