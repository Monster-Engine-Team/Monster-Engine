#include "Editors.h"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <chrono>
#include <thread>

#include "Platform.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kPipes = "monster-editor-";

bool Same(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) || a.lexically_normal() == b.lexically_normal();
}

}  // namespace

bool Editors::Ask(PipeClient& client, const std::string& tool, const std::string& arguments,
                  int milliseconds, const Waiting& waiting, std::string& result,
                  std::string& error) {
    const int id = next_++;
    if (!client.Send("{\"id\":" + std::to_string(id) + ",\"tool\":\"" + tool +
                     "\",\"arguments\":" + (arguments.empty() ? "{}" : arguments) + "}")) {
        error = "the editor was closed";
        return false;
    }
    const auto end = Clock::now() + std::chrono::milliseconds(milliseconds);
    while (Clock::now() < end) {
        std::string line;
        const auto  got = client.Receive(line, 100);
        if (got == PipeClient::Got::Closed) {
            error = "the editor was closed, or it crashed";
            return false;
        }
        if (waiting && waiting()) {
            error = "cancelled";
            return false;
        }
        if (got == PipeClient::Got::Nothing) continue;
        rapidjson::Document doc;
        doc.Parse(line.c_str(), line.size());
        // (An answer to a request that was given up may still come.)
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("id") || !doc["id"].IsInt() ||
            doc["id"].GetInt() != id || !doc.HasMember("result"))
            continue;
        rapidjson::StringBuffer                    text;
        rapidjson::Writer<rapidjson::StringBuffer> w(text);
        doc["result"].Accept(w);
        result = text.GetString();
        return true;
    }
    error = "the editor does not answer; a dialog of its own may be open";
    return false;
}

std::vector<Editors::Found> Editors::All() {
    std::vector<Found> all;
    for (const auto& pipe : PipeNames(kPipes)) {
        PipeClient  client;
        std::string result, error;
        if (!client.Connect(pipe, 500) ||
            !Ask(client, "editor_status", "", 5000, nullptr, result, error))
            continue;
        rapidjson::Document doc, status;
        doc.Parse(result.c_str());
        if (doc.HasParseError() || !doc.HasMember("content") || doc["content"].Empty()) continue;
        status.Parse(doc["content"][0]["text"].GetString());
        if (status.HasParseError() || !status.IsObject() || !status.HasMember("folder")) continue;
        all.push_back({pipe, status["project"].GetString(), status["folder"].GetString()});
    }
    return all;
}

bool Editors::Choose(std::string& error) {
    if (client_.Connected()) return true;
    const auto   all    = All();
    const Found* chosen = nullptr;
    for (const auto& one : all)
        if (project_.empty() ? all.size() == 1 : Same(FromUtf8(one.folder), project_))
            chosen = &one;
    if (!chosen) {
        if (!project_.empty()) {
            error =
                "no editor has the project " + ToUtf8(project_) +
                " open; open_project opens it. (If one is open, its Tools > MCP server is off.)";
        } else if (all.empty()) {
            error =
                "no editor is open: list_projects, then open_project. (If one is open, its "
                "Tools > MCP server is off.)";
        } else {
            error = "several editors are open; choose with open_project:";
            for (const auto& one : all) error += "\n" + one.project + ": " + one.folder;
        }
        return false;
    }
    if (!client_.Connect(chosen->pipe, 2000)) {
        error = "the editor cannot be reached";
        return false;
    }
    // It stays with this one, also when others are opened.
    project_ = FromUtf8(chosen->folder);
    return true;
}

bool Editors::Run(const std::string& tool, const std::string& arguments, int seconds,
                  const Waiting& waiting, std::string& result, std::string& error) {
    // (An editor may have been closed and opened again since the last call.)
    std::string line;
    if (client_.Connected()) client_.Receive(line, 0);
    return Choose(error) && Ask(client_, tool, arguments, seconds * 1000, waiting, result, error);
}

bool Editors::Open(const fs::path& project, const Waiting& waiting, std::string& error) {
    std::error_code ec;
    const fs::path  folder = fs::is_regular_file(project, ec) ? project.parent_path() : project;
    bool            valid  = false;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        valid |= it->path().extension() == ".mstproj";
    if (!valid) {
        error = "there is no project (.mstproj) in " + ToUtf8(folder);
        return false;
    }
    client_.Close();
    const fs::path before = std::exchange(project_, folder);
    if (Choose(error)) return true;
    if (!StartProgram(ProgramFolder() / "monster_editor.exe", {"--project", ToUtf8(folder)},
                      &error)) {
        error    = "the editor cannot be started: " + error;
        project_ = before;
        return false;
    }
    const auto end = Clock::now() + std::chrono::seconds(90);
    while (Clock::now() < end) {
        if (waiting && waiting()) {
            error = "cancelled";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (Choose(error)) return true;
    }
    error =
        "the editor was started and does not answer: it may be asking something, or its Tools > "
        "MCP server is off";
    return false;
}

}  // namespace mst
