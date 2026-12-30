#include "engine/perf/CallSites.h"

#ifdef _WIN32
#include <windows.h>
// (after windows.h)
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace se::perf {

#ifdef _WIN32
namespace {

constexpr int kDeep = 24;

struct Site {
    std::array<void*, kDeep> stack{};
    int                      depth = 0;
    std::string              name;
};

struct All {
    std::mutex                             mutex;
    std::unordered_map<uint32_t, uint32_t> byHash;
    std::deque<Site>                       sites{Site{}};  // (0 is none)
    size_t                                 named = 1;
    bool                                   naming = false;
    std::condition_variable                more, done;
};

// An allocation made in here asks for its own site (Heap.cpp): not while this thread is inside.
thread_local bool t_inside = false;
struct Inside {
    bool was = std::exchange(t_inside, true);
    ~Inside() { t_inside = was; }
};

// Never destroyed: the thread that names them outlives main.
All& Sites() {
    static All& all = *new All;
    return all;
}

constexpr std::string_view kLocal = "`anonymous namespace'::";  // a helper of one file: its caller says more

bool Wrapper(std::string_view function) {
    for (const char* start : {"std::", "operator new", "se::perf::", "se::vkgl::", "se::Texture", "se::VertexBuffer", "se::IndexBuffer", "se::VertexArray",
                              "se::ShaderStorageBuffer", "se::OpenGL", "malloc", "_malloc", "Rtl"})
        if (function.starts_with(start)) return true;
    return function.find("make_shared") != std::string_view::npos || function.find("make_unique") != std::string_view::npos;
}

std::string Short(std::string name) {
    for (const char* prefix : {"se::", "loco::"})
        if (name.starts_with(prefix)) name.erase(0, std::string_view(prefix).size());
    if (const size_t at = name.find("::<lambda"); at != std::string::npos) name.erase(at);
    if (const size_t at = name.find(kLocal); at != std::string::npos) name.erase(at, kLocal.size());
    return name.substr(0, 80);
}

std::string FunctionAt(void* address) {
    alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 512] = {};
    auto*                     symbol                          = reinterpret_cast<SYMBOL_INFO*>(room);
    symbol->SizeOfStruct                                      = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen                                        = 511;
    // (a return address is the instruction after the call)
    if (!SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(address) - 1, nullptr, symbol)) return {};
    // (a module without its .pdb names its functions after whatever it exports)
    IMAGEHLP_MODULE64 module{};
    module.SizeOfStruct = sizeof(module);
    if (!SymGetModuleInfo64(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &module) || module.SymType != SymPdb) return {};
    return symbol->Name;
}

// The .pdb beside the .exe is the one of this very build: the path a copied .exe carries leads to where it was built.
std::string FolderOfTheProgram() {
    char        path[MAX_PATH] = {};
    std::string folder(path, GetModuleFileNameA(nullptr, path, MAX_PATH));
    return folder.substr(0, folder.find_last_of('\\'));
}

std::string NameOf(const Site& site) {
    std::string last = "(no .pdb)", helper;
    for (int i = 0; i < site.depth; ++i) {
        const std::string name = FunctionAt(site.stack[static_cast<size_t>(i)]);
        if (name.empty()) continue;
        last = name;
        if (Wrapper(name)) continue;
        if (name.find(kLocal) == std::string::npos) break;
        if (helper.empty()) helper = Short(name);
    }
    last = Short(last);
    return helper.empty() || helper == last ? last : last + " > " + helper;
}

void NameThem() {
    const Inside inside;
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
    SymInitialize(GetCurrentProcess(), FolderOfTheProgram().c_str(), TRUE);
    All&             all = Sites();
    std::unique_lock lock(all.mutex);
    while (true) {
        all.more.wait(lock, [&] { return all.named < all.sites.size(); });
        const size_t at   = all.named;
        const Site   site = all.sites[at];
        lock.unlock();
        std::string name = NameOf(site);
        lock.lock();
        all.sites[at].name = std::move(name);
        ++all.named;
        all.done.notify_all();
    }
}

}  // namespace

uint32_t CallSites::Here() {
    if (t_inside) return 0;
    const Inside inside;
    Site        site;
    ULONG       hash = 0;
    site.depth       = CaptureStackBackTrace(1, kDeep, site.stack.data(), &hash);
    All&            all = Sites();
    std::lock_guard lock(all.mutex);
    const auto [at, isNew] = all.byHash.try_emplace(hash, static_cast<uint32_t>(all.sites.size()));
    if (isNew) {
        all.sites.push_back(site);
        if (all.naming) all.more.notify_one();
    }
    return at->second;
}

std::string CallSites::Name(uint32_t site, bool wait) {
    if (site == 0) return "(not known)";
    const Inside inside;
    All&             all = Sites();
    std::unique_lock lock(all.mutex);
    if (!all.naming) {
        all.naming = true;
        std::thread(NameThem).detach();
    }
    if (wait) all.done.wait(lock, [&] { return site < all.named; });
    return site < all.named ? all.sites[site].name : "(looked up)";
}
#else
uint32_t    CallSites::Here() { return 0; }
std::string CallSites::Name(uint32_t, bool) { return "(not known)"; }
#endif

}  // namespace se::perf
