#include "Update.h"

#include <Version.h>
#include <rapidjson/document.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <regex>
#include <thread>

#include "Platform.h"
#include "ProjectList.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// (After windows.h.)
#include <bcrypt.h>
#include <tlhelp32.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

namespace fs = std::filesystem;

namespace mst {
namespace {

constexpr const char* kLastRelease =
    "https://api.github.com/repos/Monster-Engine-Team/Monster-Engine/releases/latest";

fs::path OffFile() {
    return UserDataFolder() / "update-check-off";
}

// The version being installed, while it is.
fs::path StartedFile() {
    return UserDataFolder() / "updating";
}

fs::path DownloadFolder() {
    std::error_code ec;
    return fs::temp_directory_path(ec) / "MonsterEngineUpdate";
}

// As the system writes it.
std::string Native(fs::path path) {
    const std::u8string text = path.make_preferred().u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// Gets the bytes of an answer as they come; false stops it.
using Sink = std::function<bool(const char* bytes, size_t count)>;

#ifdef _WIN32

struct Internet {
    HINTERNET handle = nullptr;
    Internet(HINTERNET h) : handle(h) {}
    ~Internet() {
        if (handle) WinHttpCloseHandle(handle);
    }
    Internet(const Internet&)            = delete;
    Internet& operator=(const Internet&) = delete;
};

// Reads an address. Only https, except from this computer itself, where tests have their server.
// `missing`: the server answered that there is no such thing.
bool Get(const std::string& address, const Sink& sink, std::string& problem, bool* missing) {
    const std::wstring url = FromUtf8(address).wstring();
    wchar_t            host[256], path[4096];
    URL_COMPONENTS     parts{sizeof(parts)};
    parts.lpszHostName = host, parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
    parts.lpszUrlPath = path, parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    const bool whole  = WinHttpCrackUrl(url.c_str(), 0, 0, &parts) != 0;
    const bool secure = whole && parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!whole || (!secure && std::wstring(host) != L"127.0.0.1")) {
        problem = "Not a secure address: " + address;
        return false;
    }
    const auto fail = [&] {
        problem = "No connection to " + ToUtf8(fs::path(host)) + " (code " +
                  std::to_string(GetLastError()) + ").";
        return false;
    };
    const Internet session(WinHttpOpen(L"MonsterEngine/" SIMPLEENGINE_VERSION_STRING,
                                       WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    if (!session.handle) return fail();
    WinHttpSetTimeouts(session.handle, 10000, 10000, 15000, 15000);
    const Internet connection(WinHttpConnect(session.handle, host, parts.nPort, 0));
    if (!connection.handle) return fail();
    const Internet request(WinHttpOpenRequest(connection.handle, L"GET", path, nullptr, nullptr,
                                              nullptr, secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request.handle || !WinHttpSendRequest(request.handle, nullptr, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.handle, nullptr))
        return fail();
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        nullptr, &status, &size, nullptr);
    if (status != 200) {
        if (missing) *missing = status == 404;
        problem = ToUtf8(fs::path(host)) + " answered " + std::to_string(status) + ".";
        return false;
    }
    std::vector<char> bytes(64 * 1024);
    for (DWORD count = 0;;) {
        if (!WinHttpReadData(request.handle, bytes.data(), static_cast<DWORD>(bytes.size()),
                             &count))
            return fail();
        if (count == 0) return true;
        if (!sink(bytes.data(), count)) return false;
    }
}

// A file that nobody can write to or replace while it is held.
struct Held {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~Held() {
        Close();
    }
    void Close() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
    bool Open(const fs::path& file) {
        handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        return handle != INVALID_HANDLE_VALUE;
    }
    // In lower case. Empty when it cannot be read.
    std::string Sha256() const {
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0)
            return {};
        std::vector<UCHAR> bytes(1024 * 1024);
        UCHAR              result[32];
        DWORD              count = 0;
        bool               good  = false;
        while ((good = ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count,
                                nullptr) != 0) &&
               count > 0)
            BCryptHashData(hash, bytes.data(), count, 0);
        good = BCryptFinishHash(hash, result, sizeof(result), 0) == 0 && good;
        BCryptDestroyHash(hash);
        std::string text;
        for (const UCHAR byte : result)
            text += "0123456789abcdef"[byte >> 4], text += "0123456789abcdef"[byte & 15];
        return good ? text : std::string();
    }
};

#else

bool Get(const std::string&, const Sink&, std::string& problem, bool*) {
    problem = "not available on this system yet";
    return false;
}
struct Held {
    void Close() {}
    bool Open(const fs::path&) {
        return false;
    }
    std::string Sha256() const {
        return {};
    }
};

#endif

bool GetText(const std::string& address, std::string& text, std::string& problem,
             bool* missing = nullptr) {
    return Get(
        address,
        [&](const char* bytes, size_t count) {
            text.append(bytes, count);
            if (text.size() < 4 * 1024 * 1024) return true;
            problem = "Too long an answer from " + address;
            return false;
        },
        problem, missing);
}

std::string TextOf(const rapidjson::Value& object, const char* key) {
    const auto it = object.FindMember(key);
    return it != object.MemberEnd() && it->value.IsString() ? it->value.GetString() : "";
}

// The release in GitHub's answer. Nothing if it has no installer with its SHA-256.
std::optional<Release> ReadRelease(const std::string& json) {
    rapidjson::Document doc;
    doc.Parse(json.c_str());
    if (doc.HasParseError() || !doc.IsObject()) return {};
    Release     release;
    std::smatch version;
    const auto  tag = TextOf(doc, "tag_name");
    if (!std::regex_match(tag, version, std::regex(R"(v?(\d{1,4}\.\d{1,4}\.\d{1,4}))"))) return {};
    release.version = version[1];
    release.notes   = TextOf(doc, "body");
    std::erase(release.notes, '\r');
    const std::string name   = "MonsterEngine-" + release.version + "-Setup.exe";
    const auto        assets = doc.FindMember("assets");
    if (assets == doc.MemberEnd() || !assets->value.IsArray()) return {};
    for (const auto& one : assets->value.GetArray()) {
        if (!one.IsObject()) continue;
        const std::string file = TextOf(one, "name"), address = TextOf(one, "browser_download_url");
        if (file == name + ".sha256") release.hash = address;
        if (file != name) continue;
        release.installer = address;
        if (const auto size = one.FindMember("size");
            size != one.MemberEnd() && size->value.IsUint64())
            release.size = size->value.GetUint64();
    }
    if (release.installer.empty() || release.hash.empty() || release.size == 0) return {};
    return release;
}

}  // namespace

struct Updater::Job {
    std::atomic<bool>      cancel{false}, done{false};
    std::atomic<uint64_t>  got{0};
    std::optional<Release> release;
    std::string            problem;
    fs::path               file;
    Held                   held;  // from before it is checked until it runs

    void Check();
    void Download();
};

void Updater::Job::Check() {
    const char* other = std::getenv("SE_UPDATE_URL");
    std::string json;
    bool        none = false;
    if (GetText(other && *other ? other : kLastRelease, json, problem, &none))
        release = ReadRelease(json);
    if (none) problem.clear();  // nothing was released yet
    if (release && !OlderVersion(SIMPLEENGINE_VERSION_STRING, release->version)) release.reset();
}

void Updater::Job::Download() {
    std::string text;
    if (!GetText(release->hash, text, problem)) return;
    std::smatch published;
    if (!std::regex_search(text, published, std::regex("^[0-9a-fA-F]{64}(?![0-9a-fA-F])"))) {
        problem = "The release has no SHA-256 to check the installer with.";
        return;
    }
    std::string wanted = published[0];
    for (char& c : wanted)
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c + 32);

    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary);
    const bool    whole = Get(
        release->installer,
        [&](const char* bytes, size_t count) {
            out.write(bytes, static_cast<std::streamsize>(count));
            got += count;
            if (!out) problem = "Cannot write " + Native(file) + ". Is the disk full?";
            return out && !cancel && got <= release->size;
        },
        problem, nullptr);
    out.close();
    if (cancel || !problem.empty()) return;
    if (!whole || !out || got != release->size) {
        problem = "The download is not complete.";
    } else if (!held.Open(file) || held.Sha256() != wanted) {
        problem =
            "The download is not the file that was published (its SHA-256 differs). It was "
            "deleted and not run.";
    }
}

void Updater::Start(bool download) {
    static int count = 0;
    problem.clear();
    step     = download ? Step::Downloading : Step::Checking;
    auto job = std::make_shared<Job>();
    if (download) {
        job->release = found;
        // A folder of its own: one that was cancelled may still be writing.
        const auto now = std::chrono::system_clock::now().time_since_epoch().count();
        job->file      = DownloadFolder() / (std::to_string(now) + "-" + std::to_string(++count)) /
                    ("MonsterEngine-" + found->version + "-Setup.exe");
    }
    job_ = job;
    std::thread([job, download] {
        download ? job->Download() : job->Check();
        if (download && (job->cancel || !job->problem.empty())) {
            job->held.Close();
            std::error_code ec;
            fs::remove_all(job->file.parent_path(), ec);
        }
        job->done = true;
    }).detach();
}

void Updater::Check() {
    Start(false);
}

void Updater::Download() {
    if (found) Start(true);
}

void Updater::Cancel() {
    if (job_) job_->cancel = true;
    job_.reset();
    step = Step::Idle;
    problem.clear();
}

void Updater::Poll() {
    if (!job_ || !job_->done || (step != Step::Checking && step != Step::Downloading)) return;
    problem = job_->problem;
    if (step == Step::Checking) found = job_->release;
    step = !problem.empty() ? Step::Failed : step == Step::Checking ? Step::Idle : Step::Ready;
    if (step != Step::Ready) job_.reset();
}

float Updater::Progress() const {
    if (!job_ || !found || found->size == 0) return 0;
    return static_cast<float>(static_cast<double>(job_->got) / static_cast<double>(found->size));
}

bool Updater::Install() {
    if (step != Step::Ready || !job_) return false;
    std::error_code ec;
    fs::create_directories(UserDataFolder(), ec);
    std::ofstream(StartedFile()) << found->version << '\n';
    // Only its progress is shown, and it cannot be stopped halfway.
    if (StartProgram(job_->file,
                     {"/SILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/NOCANCEL", "/UPDATE",
                      "/DIR=" + Native(ProgramFolder()), "/LOG=" + UpdateLog()},
                     &problem))
        return true;
    fs::remove(StartedFile(), ec);
    problem = "Cannot start the installer: " + problem;
    step    = Step::Failed;
    job_.reset();
    return false;
}

bool ChecksForUpdates() {
    std::error_code ec;
    return !fs::exists(OffFile(), ec);
}

void SetChecksForUpdates(bool on) {
    std::error_code ec;
    if (on) {
        fs::remove(OffFile(), ec);
    } else {
        fs::create_directories(UserDataFolder(), ec);
        std::ofstream(OffFile()) << "Look for updates at start: off in the hub\n";
    }
}

std::string UnfinishedUpdate() {
    std::string version;
    std::ifstream(StartedFile()) >> version;
    std::error_code ec;
    fs::remove(StartedFile(), ec);
    if (!version.empty() && OlderVersion(SIMPLEENGINE_VERSION_STRING, version)) return version;
    // The installer that opened this program is still ending. One in use by another hub stays.
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::error_code       none;
        std::vector<fs::path> old;
        const auto            before = fs::file_time_type::clock::now() - std::chrono::seconds(10);
        for (fs::directory_iterator at(DownloadFolder(), none), end; !none && at != end;
             at.increment(none))
            if (fs::last_write_time(at->path(), none) < before) old.push_back(at->path());
        for (const auto& one : old) fs::remove_all(one, none);
    }).detach();
    return {};
}

std::string UpdateLog() {
    return Native(DownloadFolder() / "setup.log");
}

std::vector<std::string> OpenEditors() {
    std::vector<std::string> open;
#ifdef _WIN32
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return open;
    PROCESSENTRY32W one{sizeof(one)};
    for (BOOL more = Process32FirstW(all, &one); more; more = Process32NextW(all, &one)) {
        if (_wcsicmp(one.szExeFile, L"monster_editor.exe") != 0) continue;
        wchar_t      path[MAX_PATH * 4];
        DWORD        size = static_cast<DWORD>(std::size(path));
        const HANDLE process =
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, one.th32ProcessID);
        if (!process) continue;
        const bool      named = QueryFullProcessImageNameW(process, 0, path, &size) != 0;
        std::error_code ec;
        CloseHandle(process);
        if (!named || !fs::equivalent(fs::path(path).parent_path(), ProgramFolder(), ec)) continue;

        struct Search {
            DWORD       process;
            std::string title;
        } search{one.th32ProcessID, {}};
        EnumWindows(
            [](HWND window, LPARAM data) -> BOOL {
                auto& wanted = *reinterpret_cast<Search*>(data);
                DWORD owner  = 0;
                GetWindowThreadProcessId(window, &owner);
                if (owner != wanted.process || !IsWindowVisible(window)) return TRUE;
                wchar_t text[256] = {};
                GetWindowTextW(window, text, static_cast<int>(std::size(text)));
                // "MyGame - Main* - Monster Editor"
                const std::wstring title(text);
                const size_t       end = title.rfind(L" - Monster Editor");
                if (end == std::wstring::npos) return TRUE;
                const std::u8string name = fs::path(title.substr(0, end)).u8string();
                wanted.title.assign(reinterpret_cast<const char*>(name.data()), name.size());
                return FALSE;
            },
            reinterpret_cast<LPARAM>(&search));
        open.push_back(search.title.empty() ? "Monster Editor" : search.title);
    }
    CloseHandle(all);
#endif
    return open;
}

}  // namespace mst
