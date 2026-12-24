#include "Pipe.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// (after windows.h)
#include <sddl.h>

#include <atomic>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#endif

namespace mst {

#ifdef _WIN32

namespace {

constexpr size_t kMaxLine = 64u << 20;  // more without an end is no line of ours
constexpr DWORD  kBuffer  = 64u << 10;

std::wstring PathOf(const std::string& name) {
    return L"\\\\.\\pipe\\" + std::wstring(name.begin(), name.end());
}

struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Event()       = default;
    ~Event() {
        CloseHandle(handle);
    }
    Event(const Event&)            = delete;
    Event& operator=(const Event&) = delete;
};

// Ends an operation that was started: its buffers are no longer in use when this returns.
bool Finish(HANDLE pipe, OVERLAPPED& operation, DWORD& bytes, bool cancel) {
    if (cancel) CancelIoEx(pipe, &operation);
    return GetOverlappedResult(pipe, &operation, &bytes, TRUE) != 0;
}

// Writes all of it. False: the other side left, or `stop` was set.
bool WriteAll(HANDLE pipe, const std::string& data, HANDLE stop) {
    Event  done;
    size_t at = 0;
    while (at < data.size()) {
        OVERLAPPED operation{};
        operation.hEvent = done.handle;
        ResetEvent(done.handle);
        const DWORD size  = static_cast<DWORD>(std::min<size_t>(data.size() - at, kBuffer));
        DWORD       bytes = 0;
        if (!WriteFile(pipe, data.data() + at, size, nullptr, &operation) &&
            GetLastError() != ERROR_IO_PENDING)
            return false;
        const HANDLE waits[] = {done.handle, stop};
        const DWORD  got     = WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, INFINITE);
        if (!Finish(pipe, operation, bytes, got != WAIT_OBJECT_0) || got != WAIT_OBJECT_0)
            return false;
        at += bytes;
    }
    return true;
}

// Access for this user alone.
struct OnlyThisUser {
    SECURITY_ATTRIBUTES  attributes{sizeof(attributes), nullptr, FALSE};
    PSECURITY_DESCRIPTOR descriptor = nullptr;

    OnlyThisUser() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
        alignas(TOKEN_USER) char user[256];
        DWORD                    size = 0;
        LPWSTR                   sid  = nullptr;
        if (GetTokenInformation(token, TokenUser, user, sizeof(user), &size) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid)) {
            const std::wstring rule = L"D:P(A;;GA;;;" + std::wstring(sid) + L")";
            ConvertStringSecurityDescriptorToSecurityDescriptorW(rule.c_str(), SDDL_REVISION_1,
                                                                 &descriptor, nullptr);
            LocalFree(sid);
        }
        CloseHandle(token);
        attributes.lpSecurityDescriptor = descriptor;
    }
    ~OnlyThisUser() {
        LocalFree(descriptor);
    }
};

// Cuts what arrived into lines.
template <typename F>
bool TakeLines(std::string& pending, const char* data, size_t size, const F& line) {
    pending.append(data, size);
    size_t from = 0;
    for (size_t end; (end = pending.find('\n', from)) != std::string::npos; from = end + 1)
        line(pending.substr(from, end - from));
    pending.erase(0, from);
    return pending.size() <= kMaxLine;
}

}  // namespace

// ---- server

struct PipeServer::State {
    struct Client {
        HANDLE            pipe = INVALID_HANDLE_VALUE;
        Event             wake;
        std::mutex        lock;
        std::string       out;
        std::atomic<bool> ended{false};
        std::thread       thread;
    };

    std::wstring                           path;
    Handler                                handler;
    OnlyThisUser                           access;
    Event                                  stop;
    std::thread                            listener;
    std::mutex                             lock;
    std::map<int, std::unique_ptr<Client>> clients;
    int                                    next = 1;

    HANDLE Instance(bool first) {
        return CreateNamedPipeW(
            path.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, kBuffer, kBuffer, 0, &access.attributes);
    }

    void Listen(HANDLE pipe) {
        Event connected;
        while (pipe != INVALID_HANDLE_VALUE) {
            OVERLAPPED operation{};
            operation.hEvent = connected.handle;
            ResetEvent(connected.handle);
            bool here = ConnectNamedPipe(pipe, &operation) != 0;
            if (!here) {
                const DWORD why = GetLastError();
                here            = why == ERROR_PIPE_CONNECTED;
                if (why == ERROR_IO_PENDING) {
                    const HANDLE waits[] = {connected.handle, stop.handle};
                    const DWORD  got     = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    DWORD        bytes   = 0;
                    here                 = Finish(pipe, operation, bytes, got != WAIT_OBJECT_0) &&
                           got == WAIT_OBJECT_0;
                }
            }
            if (WaitForSingleObject(stop.handle, 0) == WAIT_OBJECT_0) break;
            if (here) {
                std::scoped_lock hold(lock);
                // (those that left)
                for (auto it = clients.begin(); it != clients.end();) {
                    if (it->second->ended) {
                        it->second->thread.join();
                        it = clients.erase(it);
                    } else {
                        ++it;
                    }
                }
                const int id     = next++;
                auto&     client = *(clients[id] = std::make_unique<Client>());
                client.pipe      = pipe;
                client.thread    = std::thread([this, id, &client] { Serve(id, client); });
            } else {
                CloseHandle(pipe);
            }
            pipe = Instance(false);
        }
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    }

    void Serve(int id, Client& client) {
        std::vector<char> buffer(kBuffer);
        std::string       pending;
        Event             arrived;
        bool              reading = false, alive = true;
        OVERLAPPED        read{};
        read.hEvent = arrived.handle;
        while (alive) {
            if (!reading) {
                ResetEvent(arrived.handle);
                if (!ReadFile(client.pipe, buffer.data(), kBuffer, nullptr, &read) &&
                    GetLastError() != ERROR_IO_PENDING)
                    break;
                reading = true;
            }
            const HANDLE waits[] = {stop.handle, client.wake.handle, arrived.handle};
            const DWORD  got     = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
            if (got == WAIT_OBJECT_0 + 1) {
                std::string out;
                {
                    std::scoped_lock hold(client.lock);
                    ResetEvent(client.wake.handle);
                    out.swap(client.out);
                }
                alive = WriteAll(client.pipe, out, stop.handle);
            } else if (got == WAIT_OBJECT_0 + 2) {
                DWORD bytes = 0;
                alive       = Finish(client.pipe, read, bytes, false) &&
                        TakeLines(pending, buffer.data(), bytes,
                                  [&](std::string line) { handler(id, std::move(line)); });
                reading = false;
            } else {
                break;
            }
        }
        DWORD bytes = 0;
        if (reading) Finish(client.pipe, read, bytes, true);
        DisconnectNamedPipe(client.pipe);
        CloseHandle(client.pipe);
        client.ended = true;
    }
};

PipeServer::PipeServer() = default;
PipeServer::~PipeServer() {
    Stop();
}

bool PipeServer::Running() const {
    return state_ != nullptr;
}

bool PipeServer::Start(const std::string& name, Handler handler, std::string* error) {
    Stop();
    auto state     = std::make_unique<State>();
    state->path    = PathOf(name);
    state->handler = std::move(handler);
    // (Without the rule that keeps others out there is no server.)
    const HANDLE first = state->access.descriptor ? state->Instance(true) : INVALID_HANDLE_VALUE;
    if (first == INVALID_HANDLE_VALUE) {
        if (error) *error = std::system_category().message(static_cast<int>(GetLastError()));
        return false;
    }
    state_           = std::move(state);
    state_->listener = std::thread([s = state_.get(), first] { s->Listen(first); });
    return true;
}

void PipeServer::Stop() {
    if (!state_) return;
    SetEvent(state_->stop.handle);
    state_->listener.join();
    for (auto& [id, client] : state_->clients) client->thread.join();
    state_.reset();
}

void PipeServer::Send(int client, std::string line) {
    if (!state_) return;
    std::scoped_lock hold(state_->lock);
    const auto       it = state_->clients.find(client);
    if (it == state_->clients.end() || it->second->ended) return;
    std::scoped_lock both(it->second->lock);
    it->second->out += line;
    it->second->out += '\n';
    SetEvent(it->second->wake.handle);
}

// ---- client

struct PipeClient::State {
    HANDLE                   pipe = INVALID_HANDLE_VALUE;
    std::string              pending;
    std::vector<std::string> lines;

    ~State() {
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    }
};

PipeClient::PipeClient()  = default;
PipeClient::~PipeClient() = default;

bool PipeClient::Connected() const {
    return state_ != nullptr;
}
void PipeClient::Close() {
    state_.reset();
}

bool PipeClient::Connect(const std::string& name, int milliseconds) {
    Close();
    auto                     state = std::make_unique<State>();
    const std::wstring       path  = PathOf(name);
    const unsigned long long end   = GetTickCount64() + static_cast<unsigned>(milliseconds);
    while (state->pipe == INVALID_HANDLE_VALUE) {
        // (Identification only: the server cannot act in this user's name.)
        state->pipe = CreateFileW(
            path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (state->pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY || GetTickCount64() >= end) return false;
        WaitNamedPipeW(path.c_str(), 50);
    }
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(state->pipe, &server) ||
        !name.ends_with("-" + std::to_string(server)))
        return false;
    state_ = std::move(state);
    return true;
}

bool PipeClient::Send(const std::string& line) {
    if (state_ && WriteAll(state_->pipe, line + "\n", nullptr)) return true;
    Close();
    return false;
}

PipeClient::Got PipeClient::Receive(std::string& line, int milliseconds) {
    if (!state_) return Got::Closed;
    const unsigned long long end = GetTickCount64() + static_cast<unsigned>(milliseconds);
    std::vector<char>        buffer(kBuffer);
    Event                    arrived;
    while (state_->lines.empty()) {
        // (Asked first how much there is: a read that is cancelled could lose what just came.)
        DWORD ready = 0;
        if (!PeekNamedPipe(state_->pipe, nullptr, 0, nullptr, &ready, nullptr)) {
            Close();
            return Got::Closed;
        }
        if (!ready) {
            if (GetTickCount64() >= end) return Got::Nothing;
            Sleep(5);
            continue;
        }
        OVERLAPPED read{};
        read.hEvent = arrived.handle;
        ResetEvent(arrived.handle);
        DWORD bytes = 0;
        if ((!ReadFile(state_->pipe, buffer.data(), std::min(ready, kBuffer), nullptr, &read) &&
             GetLastError() != ERROR_IO_PENDING) ||
            !Finish(state_->pipe, read, bytes, false) ||
            !TakeLines(state_->pending, buffer.data(), bytes,
                       [&](std::string one) { state_->lines.push_back(std::move(one)); })) {
            Close();
            return Got::Closed;
        }
    }
    line = std::move(state_->lines.front());
    state_->lines.erase(state_->lines.begin());
    return Got::Line;
}

std::vector<std::string> PipeNames(const std::string& prefix) {
    std::vector<std::string> names;
    WIN32_FIND_DATAW         found;
    const HANDLE             list = FindFirstFileW(L"\\\\.\\pipe\\*", &found);
    if (list == INVALID_HANDLE_VALUE) return names;
    do {
        std::string name;
        for (const wchar_t* c = found.cFileName; *c; ++c)
            name += *c < 128 ? static_cast<char>(*c) : '?';
        if (name.starts_with(prefix)) names.push_back(name);
    } while (FindNextFileW(list, &found));
    FindClose(list);
    return names;
}

#else

struct PipeServer::State {};
struct PipeClient::State {};

PipeServer::PipeServer()  = default;
PipeServer::~PipeServer() = default;
bool PipeServer::Start(const std::string&, Handler, std::string* error) {
    if (error) *error = "not available on this system yet";
    return false;
}
void PipeServer::Stop() {}
bool PipeServer::Running() const {
    return false;
}
void PipeServer::Send(int, std::string) {}

PipeClient::PipeClient()  = default;
PipeClient::~PipeClient() = default;
bool PipeClient::Connect(const std::string&, int) {
    return false;
}
void PipeClient::Close() {}
bool PipeClient::Connected() const {
    return false;
}
bool PipeClient::Send(const std::string&) {
    return false;
}
PipeClient::Got PipeClient::Receive(std::string&, int) {
    return Got::Closed;
}
std::vector<std::string> PipeNames(const std::string&) {
    return {};
}

#endif

}  // namespace mst
