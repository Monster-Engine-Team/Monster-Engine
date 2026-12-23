#pragma once
/**
 * Remote.h - lets monster_mcp work in this editor. Its requests come through a pipe of this user's
 * alone (Pipe.h), one JSON object a line, and are carried out between frames:
 *
 *   {"id": 1, "tool": "get_scene", "arguments": {...}}
 *   {"id": 1, "result": {"content": [{"type": "text", "text": "..."}], "isError": false}}
 */
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "Pipe.h"
#include "RemoteTools.h"

namespace mst {

class Remote {
   public:
    Remote(Editor& editor, ViewportPanel& viewport, InterfacePanel& interface,
           ConsolePanel& console)
        : tools_{editor, viewport, interface, console} {}
    ~Remote() {
        Stop();
    }

    void Start();
    void Stop();
    bool Running() const {
        return server_.Running();
    }
    void Update();  // every frame, between two

    // The user's choice, kept for every project. On, unless turned off.
    static bool Wanted();
    static void Want(bool on);
    // What to put in an MCP client's configuration, for this project.
    static std::string Setup();

   private:
    struct Request {
        int         client = 0;
        std::string line;
    };
    struct Waiting {
        int                client = 0;
        std::string        id;  // as JSON
        RemoteTools::Later later;
    };
    void Handle(const Request& request);
    void Answer(int client, const std::string& id, const RemoteTools::Result& result);

    RemoteTools          tools_;
    std::mutex           lock_;
    std::vector<Request> inbox_;  // (written by the server's threads)
    std::vector<Waiting> waiting_;
    PipeServer           server_;  // last: its threads end before the rest goes
};

}  // namespace mst
