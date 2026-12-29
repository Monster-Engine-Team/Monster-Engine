#include "Platform.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// (After windows.h.)
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#pragma comment(lib, "winmm.lib")
#endif

namespace fs = std::filesystem;

namespace mst {

std::string ToUtf8(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

fs::path FromUtf8(const std::string& text) {
    return {std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size())};
}

struct Command::State {
    std::mutex               lock;
    std::vector<std::string> lines;
    std::atomic<bool>        running{false};
    std::atomic<int>         exitCode{0};
#ifdef _WIN32
    HANDLE job = nullptr;
    ~State() {
        if (job) CloseHandle(job);
    }
#endif
};

Command::Command() = default;
Command::~Command() {
    Stop();
}
bool Command::Running() const {
    return state_ && state_->running;
}
int Command::ExitCode() const {
    return state_ ? state_->exitCode.load() : 0;
}
std::vector<std::string> Command::TakeLines() {
    if (!state_) return {};
    std::scoped_lock hold(state_->lock);
    return std::exchange(state_->lines, {});
}

#ifdef _WIN32

namespace {

std::wstring Wide(const std::string& utf8) {
    return FromUtf8(utf8).wstring();
}

// One argument as the C runtime of the program that gets it will read it.
std::wstring Quoted(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out     = L"\"";
    size_t       slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}

std::wstring CommandLine(const std::vector<std::string>& args) {
    std::wstring line;
    for (const auto& arg : args) line += (line.empty() ? L"" : L" ") + Quoted(Wide(arg));
    return line;
}

std::string LastError() {
    return std::system_category().message(static_cast<int>(GetLastError()));
}

// Compilers write in the console's code page.
std::string LineToUtf8(const std::string& line) {
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(),
                            static_cast<int>(line.size()), nullptr, 0) > 0 ||
        line.empty())
        return line;
    const int wide =
        MultiByteToWideChar(CP_OEMCP, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
    std::wstring text(static_cast<size_t>(wide), L'\0');
    MultiByteToWideChar(CP_OEMCP, 0, line.data(), static_cast<int>(line.size()), text.data(), wide);
    const int size =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, out.data(), size, nullptr, nullptr);
    return out;
}

struct Dialog {
    HRESULT      com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileDialog* dialog   = nullptr;
    IFileOpenDialog* open = nullptr;

    Dialog(bool save, const std::string& title, const FileKind& kind, const fs::path& start,
           DWORD options) {
        if (save) {
            CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(&dialog));
        } else if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                              IID_PPV_ARGS(&open)))) {
            dialog = open;
        }
        if (!dialog) return;
        DWORD had = 0;
        dialog->GetOptions(&had);
        dialog->SetOptions(had | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | options);
        dialog->SetTitle(Wide(title).c_str());
        if (!kind.extensions.empty()) {
            std::wstring       pattern, first;
            std::istringstream words(kind.extensions);
            for (std::string word; words >> word;) {
                pattern += (pattern.empty() ? L"*" : L";*") + Wide(word);
                if (first.empty()) first = Wide(word.substr(1));
            }
            const std::wstring      name = Wide(kind.name);
            const COMDLG_FILTERSPEC filter{name.c_str(), pattern.c_str()};
            dialog->SetFileTypes(1, &filter);
            dialog->SetDefaultExtension(first.c_str());
        }
        IShellItem*     folder = nullptr;
        std::error_code ec;
        if (!start.empty() &&
            SUCCEEDED(SHCreateItemFromParsingName(fs::absolute(start, ec).make_preferred().c_str(),
                                                  nullptr, IID_PPV_ARGS(&folder)))) {
            dialog->SetFolder(folder);
            folder->Release();
        }
    }
    ~Dialog() {
        if (dialog) dialog->Release();
        if (SUCCEEDED(com)) CoUninitialize();
    }
    bool Show() {
        return dialog && SUCCEEDED(dialog->Show(GetActiveWindow()));
    }
    static fs::path PathOf(IShellItem* item) {
        PWSTR    text = nullptr;
        fs::path path;
        if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &text))) path = text;
        CoTaskMemFree(text);
        if (item) item->Release();
        return path;
    }
    fs::path Result() {
        IShellItem* item = nullptr;
        dialog->GetResult(&item);
        return PathOf(item);
    }
};

}  // namespace

fs::path PickFolder(const std::string& title, const fs::path& start) {
    Dialog dialog(false, title, {}, start, FOS_PICKFOLDERS);
    return dialog.Show() ? dialog.Result() : fs::path();
}

std::vector<fs::path> PickFiles(const std::string& title, const FileKind& kind,
                                const fs::path& start) {
    Dialog                dialog(false, title, kind, start, FOS_ALLOWMULTISELECT);
    std::vector<fs::path> files;
    IShellItemArray*      items = nullptr;
    if (!dialog.Show() || FAILED(dialog.open->GetResults(&items))) return files;
    DWORD count = 0;
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, &item))) files.push_back(Dialog::PathOf(item));
    }
    items->Release();
    return files;
}

fs::path PickSaveFile(const std::string& title, const FileKind& kind, const fs::path& start,
                      const std::string& name) {
    Dialog dialog(true, title, kind, start, FOS_OVERWRITEPROMPT);
    if (dialog.dialog) dialog.dialog->SetFileName(Wide(name).c_str());
    return dialog.Show() ? dialog.Result() : fs::path();
}

void ShowInFolder(const fs::path& path) {
    std::error_code ec;
    const fs::path  whole = fs::absolute(path, ec).lexically_normal().make_preferred();
    if (fs::is_directory(whole, ec)) {
        ShellExecuteW(nullptr, L"open", whole.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(nullptr, L"open", L"explorer.exe",
                      (L"/select,\"" + whole.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    }
}

bool MoveToTrash(const fs::path& path) {
    std::error_code ec;
    std::wstring    from = fs::absolute(path, ec).lexically_normal().make_preferred().wstring();
    from.push_back(L'\0');  // (a list, ended by an empty name)
    SHFILEOPSTRUCTW what{};
    what.wFunc  = FO_DELETE;
    what.pFrom  = from.c_str();
    what.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&what) == 0 && !what.fAnyOperationsAborted;
}

bool PlayWav(const fs::path& file) {
    return PlaySoundW(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT) != 0;
}

bool PlaySamples(std::span<const int16_t> samples, int channels, int rate) {
    StopWav();
    static std::vector<uint8_t> wav;  // (read while it plays)
    wav.clear();
    const auto text   = [](const char* four) { wav.insert(wav.end(), four, four + 4); };
    const auto number = [](size_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) wav.push_back(static_cast<uint8_t>(value >> (8 * i)));
    };
    const size_t size = samples.size_bytes(), frame = sizeof(int16_t) * channels;
    text("RIFF"), number(36 + size, 4), text("WAVE");
    text("fmt "), number(16, 4), number(WAVE_FORMAT_PCM, 2), number(channels, 2), number(rate, 4);
    number(rate * frame, 4), number(frame, 2), number(16, 2);
    text("data"), number(size, 4);
    const auto* bytes = reinterpret_cast<const uint8_t*>(samples.data());
    wav.insert(wav.end(), bytes, bytes + size);
    return PlaySoundW(reinterpret_cast<const wchar_t*>(wav.data()), nullptr,
                      SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != 0;
}

void StopWav() {
    PlaySoundW(nullptr, nullptr, 0);
}

bool StartProgram(const fs::path& program, const std::vector<std::string>& args,
                  std::string* error) {
    std::vector<std::string> all{ToUtf8(program)};
    all.insert(all.end(), args.begin(), args.end());
    std::wstring        line = CommandLine(all);
    STARTUPINFOW        startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    // Out of the job this program may be in, if it can: else it would end with it.
    const auto start = [&](DWORD flags) {
        std::wstring own = line;  // (CreateProcess may write in it)
        return CreateProcessW(program.c_str(), own.data(), nullptr, nullptr, FALSE,
                              CREATE_NO_WINDOW | flags, nullptr, nullptr, &startup, &process) != 0;
    };
    if (!start(CREATE_BREAKAWAY_FROM_JOB) && !start(0)) {
        if (error) *error = LastError();
        return false;
    }
    CloseHandle(process.hThread), CloseHandle(process.hProcess);
    return true;
}

fs::path ProgramFolder() {
    wchar_t path[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return fs::path(path).parent_path();
}

bool Command::Start(const std::vector<std::string>& args, const fs::path& folder,
                    std::string* error) {
    Stop();
    auto                state = std::make_shared<State>();
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE              read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inherit, 0)) {
        if (error) *error = LastError();
        return false;
    }
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);

    // The whole family of processes ends with the job: cmake starts msbuild, which starts others.
    state->job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(state->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags    = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = write;
    PROCESS_INFORMATION process{};
    std::wstring        line = CommandLine(args);
    const bool          made = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                                              CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(),
                                              &startup, &process);
    if (!made && error) *error = LastError();
    CloseHandle(write);
    if (!made) {
        CloseHandle(read);
        return false;
    }
    AssignProcessToJobObject(state->job, process.hProcess);
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    state->running = true;
    state_         = state;
    std::thread([state, read, handle = process.hProcess] {
        std::string rest;
        char        bytes[4096];
        DWORD       count = 0;
        const auto  put   = [&](std::string text) {
            while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
            text = LineToUtf8(text);
            std::scoped_lock hold(state->lock);
            state->lines.push_back(std::move(text));
        };
        while (ReadFile(read, bytes, sizeof(bytes), &count, nullptr) && count > 0) {
            rest.append(bytes, count);
            for (size_t end; (end = rest.find('\n')) != std::string::npos; rest.erase(0, end + 1))
                put(rest.substr(0, end));
        }
        if (!rest.empty()) put(rest);
        WaitForSingleObject(handle, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(handle, &code);
        CloseHandle(handle), CloseHandle(read);
        state->exitCode = static_cast<int>(code);
        state->running  = false;
    }).detach();
    return true;
}

void Command::Stop() {
    if (Running()) TerminateJobObject(state_->job, 1);
}

fs::path UserDataFolder() {
    if (const wchar_t* folder = _wgetenv(L"SE_USER_DIR"); folder && *folder) return folder;
    const wchar_t* roaming = _wgetenv(L"APPDATA");
    return fs::path(roaming ? roaming : L".") / "MonsterEngine";
}

fs::path DocumentsFolder() {
    PWSTR    folder = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &folder))) out = folder;
    CoTaskMemFree(folder);
    return out;
}

void CloseOwnConsole() {
    DWORD processes[2];
    if (GetConsoleProcessList(processes, 2) == 1) FreeConsole();
}

std::string SystemLanguage() {
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name,
                     LOCALE_NAME_MAX_LENGTH, 0);
    const std::wstring language(name);
    return ToUtf8(language.substr(0, language.find(L'-')));
}

void ShowError(const std::string& title, const std::string& text) {
    MessageBoxW(nullptr, FromUtf8(text).c_str(), FromUtf8(title).c_str(), MB_OK | MB_ICONERROR);
}

#else

fs::path PickFolder(const std::string&, const fs::path&) {
    return {};
}
std::vector<fs::path> PickFiles(const std::string&, const FileKind&, const fs::path&) {
    return {};
}
fs::path PickSaveFile(const std::string&, const FileKind&, const fs::path&, const std::string&) {
    return {};
}
void ShowInFolder(const fs::path&) {}
bool PlayWav(const fs::path&) {
    return false;
}

bool PlaySamples(std::span<const int16_t>, int, int) {
    return false;
}

void StopWav() {}

bool MoveToTrash(const fs::path&) {
    return false;
}
bool StartProgram(const fs::path&, const std::vector<std::string>&, std::string* error) {
    if (error) *error = "not available on this system yet";
    return false;
}
fs::path ProgramFolder() {
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).parent_path();
}
bool Command::Start(const std::vector<std::string>&, const fs::path&, std::string* error) {
    if (error) *error = "not available on this system yet";
    return false;
}
void     Command::Stop() {}
fs::path UserDataFolder() {
    if (const char* folder = std::getenv("SE_USER_DIR"); folder && *folder) return folder;
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : ".") / ".config" / "MonsterEngine";
}
fs::path DocumentsFolder() {
    const char* home = std::getenv("HOME");
    return home ? home : ".";
}
void        CloseOwnConsole() {}
std::string SystemLanguage() {
    const char* language = std::getenv("LANG");
    return std::string(language ? language : "en").substr(0, 2);
}
void ShowError(const std::string& title, const std::string& text) {
    std::fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
}

#endif

}  // namespace mst
