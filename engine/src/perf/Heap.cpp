#include "engine/perf/Heap.h"

#ifdef _WIN32
#include <windows.h>
// (after windows.h)
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <mutex>
#include <new>
#include <unordered_map>

#include "engine/perf/CallSites.h"

namespace se::perf {

void* TakeCounted(size_t bytes);
void  GiveCounted(void* block);

namespace {

thread_local HeapUse t_use;
thread_local bool    t_noting = false;  // what the notes themselves take is not noted

struct Held {
    uint32_t site;
    size_t   bytes;
};

// Every block that is held, in shares so that threads seldom wait for each other.
struct Share {
    std::mutex                      mutex;
    std::unordered_map<void*, Held> held;
};

std::array<Share, 64>& Shares() {
    static std::array<Share, 64>& all = *new std::array<Share, 64>;
    return all;
}

Share& ShareOf(void* block) { return Shares()[(reinterpret_cast<uintptr_t>(block) >> 4) % 64]; }

// 0 not asked yet, 1 no, 2 yes. (Plain: the first allocation comes before any thread.)
int  g_wanted = 0;
bool Wanted() {
    if (g_wanted == 0) {
        const char* v = std::getenv("SE_MEMORY_LOG");
        g_wanted      = v && v[0] == '1' ? 2 : 1;
    }
    return g_wanted == 2;
}

void NoteTaken(void* block, size_t bytes) {
    if (t_noting) return;
    t_noting            = true;
    const uint32_t site = CallSites::Here();
    Share&         s    = ShareOf(block);
    {
        std::lock_guard lock(s.mutex);
        s.held[block] = {site, bytes};
    }
    t_noting = false;
}

void NoteGiven(void* block) {
    if (t_noting) return;
    t_noting = true;
    Share& s = ShareOf(block);
    {
        std::lock_guard lock(s.mutex);
        s.held.erase(block);
    }
    t_noting = false;
}

}  // namespace

void* TakeCounted(size_t bytes) {
    ++t_use.allocations;
    t_use.bytes += bytes;
    while (true) {
        if (void* block = std::malloc(bytes ? bytes : 1)) {
            if (Wanted()) NoteTaken(block, bytes);
            return block;
        }
        const std::new_handler more = std::get_new_handler();
        if (!more) throw std::bad_alloc();
        more();
    }
}

void GiveCounted(void* block) {
    if (block && g_wanted == 2) NoteGiven(block);
    std::free(block);
}

HeapUse HeapUseOfThisThread() { return t_use; }

std::vector<HeapHolder> HeapHolders(size_t most) {
    std::vector<HeapHolder> out;
    if (!Wanted()) return out;
    t_noting = true;
    std::unordered_map<uint32_t, HeapUse> bySite;
    for (Share& s : Shares()) {
        std::lock_guard lock(s.mutex);
        for (const auto& [block, held] : s.held) {
            HeapUse& u = bySite[held.site];
            ++u.allocations, u.bytes += held.bytes;
        }
    }
    std::map<std::string, HeapHolder> byName;
    for (const auto& [site, use] : bySite) {
        const std::string name = CallSites::Name(site, true);
        HeapHolder&       h    = byName[name];
        h.name = name, h.allocations += use.allocations, h.bytes += use.bytes;
    }
    for (auto& [name, h] : byName) out.push_back(h);
    std::sort(out.begin(), out.end(), [](const HeapHolder& a, const HeapHolder& b) { return a.bytes > b.bytes; });
    if (out.size() > most) out.resize(most);
    t_noting = false;
    return out;
}

double ProcessMegabytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX now{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&now), sizeof now)) return static_cast<double>(now.PrivateUsage) / 1e6;
#endif
    return 0.0;
}

}  // namespace se::perf

void* operator new(size_t bytes) { return se::perf::TakeCounted(bytes); }
void* operator new[](size_t bytes) { return se::perf::TakeCounted(bytes); }
void  operator delete(void* block) noexcept { se::perf::GiveCounted(block); }
void  operator delete[](void* block) noexcept { se::perf::GiveCounted(block); }
void  operator delete(void* block, size_t) noexcept { se::perf::GiveCounted(block); }
void  operator delete[](void* block, size_t) noexcept { se::perf::GiveCounted(block); }
