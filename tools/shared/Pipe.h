#pragma once
/**
 * Pipe.h - lines of text between two programs of the same user on this computer.
 */
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mst {

class PipeServer {
   public:
    // Called from a thread of the server's, once a line.
    using Handler = std::function<void(int client, std::string line)>;

    PipeServer();
    ~PipeServer();  // stops it

    // Only this user's programs can connect, and only from this computer.
    bool Start(const std::string& name, Handler handler, std::string* error = nullptr);
    void Stop();
    bool Running() const;

    void Send(int client, std::string line);  // does not wait; a client that left is ignored

   private:
    struct State;
    std::unique_ptr<State> state_;
};

class PipeClient {
   public:
    PipeClient();
    ~PipeClient();

    // `name` ends with the process id of the program that serves it, which is checked.
    bool Connect(const std::string& name, int milliseconds);
    void Close();
    bool Connected() const;

    bool Send(const std::string& line);
    enum class Got { Line, Nothing, Closed };
    Got Receive(std::string& line, int milliseconds);

   private:
    struct State;
    std::unique_ptr<State> state_;
};

// The names in use that start with `prefix`.
std::vector<std::string> PipeNames(const std::string& prefix);

}  // namespace mst
