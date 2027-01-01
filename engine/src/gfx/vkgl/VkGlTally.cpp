// What each pass asked of the GPU and who holds the video memory, for the frame log (perf/FrameLog.h).
#if SE_HAS_VULKAN
#include <algorithm>
#include <map>
#include <string>

#include "VkGlCore.h"
#include "engine/Log.h"
#include "engine/gfx/Overdraw.h"
#include "engine/perf/CallSites.h"
#include "engine/perf/FrameLog.h"

namespace se::vkgl {

PassTally g_tally;
uint32_t  g_site = 0;

using perf::FrameLog;

namespace {

constexpr uint32_t kPassQueries = 2048;  // a frame
constexpr const char* kAfterMarks = "after the last mark";
constexpr VkQueryPipelineStatisticFlags kStatistics =
    VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
constexpr const char* kStatisticNames[] = {"gpu: primitives", "gpu: vertices shaded", "gpu: primitives drawn", "gpu: pixels shaded",
                                           "gpu: compute invocations"};  // (in the order of the bits)

struct {
    uint32_t frame    = 0;
    int64_t  since    = 0;      // the worker's clock at the last mark
    bool     on       = false;  // between a frame's begin and its end
    bool     counting = false;  // SE_FRAME_DETAIL's queries
    bool     open     = false;
} g_pass;

bool MakePool() {
    if (g->passPool) return true;
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType          = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    qi.queryCount         = kPassQueries * kFrames;
    qi.pipelineStatistics = kStatistics;
    if (vkCreateQueryPool(g->dev, &qi, nullptr, &g->passPool) != VK_SUCCESS) return false;
    vkResetQueryPool(g->dev, g->passPool, 0, qi.queryCount);
    return true;
}

void Open() {
    // Starting a command buffer calls TallyResume, which opens its own slot.
    // Reserving here first would leave one query without a matching end.
    if (!g->cmd) {
        Cmd();
        return;
    }
    if (g_pass.open) return;
    FrameRes& f = Frame();
    if (f.passQueries.size() >= kPassQueries) {
        ++f.droppedStats;
        return;
    }
    const uint32_t slot = g->frameIndex * kPassQueries + static_cast<uint32_t>(f.passQueries.size());
    f.passQueries.push_back({nullptr, slot});
    vkCmdBeginQuery(g->cmd, g->passPool, slot, 0);
    g_pass.open = true;
}

void Close() {
    if (!g_pass.open) return;
    vkCmdEndQuery(g->cmd, g->passPool, Frame().passQueries.back().slot);
    g_pass.open = false;
}

// Those since the last mark are `pass`'s.
void NameQueries(const char* pass) {
    auto& all = Frame().passQueries;
    for (auto at = all.rbegin(); at != all.rend() && !at->pass; ++at) at->pass = pass;
}

void LogTally(const char* pass, const PassTally& t) {
    const std::pair<const char*, double> counts[] = {
        {"draws", t.draws},
        {"draws the GPU sizes", t.indirect},
        {"dispatches", t.dispatches},
        {"triangles", static_cast<double>(t.triangles)},
        {"targets begun", t.targets},
        {"target width", t.width},
        {"target height", t.height},
        {"uploads", t.copies},
        {"texture uploads", t.textureCopies},
        {"texture KB uploaded", static_cast<double>(t.textureBytes) / 1e3},
        {"KB uploaded", static_cast<double>(t.uploaded) / 1e3},
        {"barriers", t.barriers},
    };
    for (const auto& [name, value] : counts)
        if (value > 0.0) FrameLog::Get().CountOf(g_pass.frame, pass, name, value);
}

// What the calls between two frames' marks did (the picture's last touches, loading) is of the frame before.
void Turn(const char* pass) {
    const int64_t now = FrameLog::Now();
    if (g_pass.on) {
        FrameLog::Get().Cpu(pass, g_pass.since, now);
        LogTally(pass, g_tally);
    }
    g_tally      = {};
    g_pass.since = now;
}

}  // namespace

void TallyDraw(GLenum mode, uint64_t vertices, uint64_t instances) {
    ++g_tally.draws;
    if (mode == GL_TRIANGLES) g_tally.triangles += vertices / 3 * instances;
    else if ((mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) && vertices > 2) g_tally.triangles += (vertices - 2) * instances;
}

void TallyTarget(uint32_t width, uint32_t height) {
    ++g_tally.targets;
    if (static_cast<uint64_t>(width) * height > static_cast<uint64_t>(g_tally.width) * g_tally.height) g_tally.width = width, g_tally.height = height;
}

void TallyBegin(uint32_t frame) {
    if (g_pass.on) TallyFrameEnd();
    // Streaming also uploads images before the first pass of a frame.
    if (g_tally.textureCopies) {
        FrameLog::Get().CountOf(frame, "before passes", "texture uploads", g_tally.textureCopies);
        FrameLog::Get().CountOf(frame, "before passes", "texture KB uploaded", static_cast<double>(g_tally.textureBytes) / 1e3);
    }
    Turn(kAfterMarks);
    g_pass.frame    = frame;
    g_pass.on       = true;
    g_pass.counting = FrameLog::Detail() && !OverdrawOn() && g->passStatistics && MakePool();
    if (!g_pass.counting) return;
    EndScope();
    Open();
}

void TallyEnd(const char* pass) {
    if (!g_pass.on) return;
    Turn(pass);
    if (!g_pass.counting) return;
    EndScope();  // (a query may hold whole render passes, not a part of one)
    Close();
    NameQueries(pass);
    Open();
}

void TallyPause() {
    if (g_pass.counting) Close();
}

void TallyResume() {
    if (g_pass.counting) Open();
}

void TallyFrameEnd() {
    if (!g_pass.on) return;
    Turn(kAfterMarks);
    g_pass.on = false;
    if (!g_pass.counting) return;
    Close();
    NameQueries(kAfterMarks);
    g_pass.counting = false;
}

void TallyCollect(FrameRes& f) {
    if (f.passQueries.empty()) return;
    for (const FrameRes::PassQuery& q : f.passQueries) {
        uint64_t v[std::size(kStatisticNames)] = {};
        if (vkGetQueryPoolResults(g->dev, g->passPool, q.slot, 1, sizeof v, v, sizeof v, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
            ++f.droppedStats;
            continue;
        }
        for (size_t i = 0; i < std::size(v); ++i)
            if (v[i]) FrameLog::Get().CountOf(f.logged, q.pass ? q.pass : kAfterMarks, kStatisticNames[i], static_cast<double>(v[i]));
    }
    FrameLog::Get().CountOf(f.logged, "", "Vulkan statistics slots", static_cast<double>(f.passQueries.size()));
    if (f.droppedStats) FrameLog::Get().CountOf(f.logged, "", "Vulkan statistics dropped", f.droppedStats);
    f.droppedStats = 0;
    vkResetQueryPool(g->dev, g->passPool, f.passQueries.front().slot, static_cast<uint32_t>(f.passQueries.size()));
    f.passQueries.clear();
}

// --- memory --------------------------------------------------------------------------------------

namespace {

struct Holder {
    const char* what = nullptr;  // its name when no site is known
    uint64_t    bytes = 0;
    uint32_t    pieces = 0;
};
std::map<uint32_t, Holder> g_holders;        // by site; those without one from kNoSite down
constexpr uint32_t         kNoSite = ~0u;
constexpr VkDeviceSize     kNoted  = 1 << 20;  // a piece this large is written down when it is made

uint32_t HolderOf(uint32_t site, const char* what) {
    if (site) return site;
    for (uint32_t key = kNoSite;; --key) {
        Holder& h = g_holders[key];
        if (!h.what) h.what = what;
        if (h.what == what) return key;
    }
}

VkDeviceSize SizeOf(VmaAllocation a) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(g->vma, a, &info);
    return info.size;
}

}  // namespace

void MemoryTaken(VmaAllocation a, uint32_t site, const char* what) {
    const uint32_t     key  = HolderOf(site, what);
    const VkDeviceSize size = SizeOf(a);
    Holder&            h    = g_holders[key];
    h.bytes += size, ++h.pieces;
    vmaSetAllocationUserData(g->vma, a, reinterpret_cast<void*>(static_cast<uintptr_t>(key)));
    if (size >= kNoted && FrameLog::On()) FrameLog::Get().Note("video memory taken by " + (site ? perf::CallSites::Name(site) : what), static_cast<double>(size) / 1e6);
}

void MemoryGiven(VmaAllocation a) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(g->vma, a, &info);
    Holder& h = g_holders[static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info.pUserData))];
    h.bytes -= info.size, --h.pieces;
}

void TallyMemory(bool last) {
    FrameLog& log = FrameLog::Get();
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(g->vma, budgets);
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(g->vma, &memory);
    double used = 0.0, room = 0.0;
    for (uint32_t i = 0; i < memory->memoryHeapCount; ++i)
        if (memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) used += static_cast<double>(budgets[i].usage), room += static_cast<double>(budgets[i].budget);
    log.Count("VRAM: MB used", used / 1e6);
    log.Count("VRAM: MB there is room for", room / 1e6);
    std::map<std::string, std::pair<uint64_t, uint32_t>> byName;
    for (const auto& [key, h] : g_holders) {
        auto& [bytes, pieces] = byName[h.what ? h.what : perf::CallSites::Name(key, last)];
        bytes += h.bytes, pieces += h.pieces;
    }
    for (const auto& [name, held] : byName) {
        if (!held.second) continue;
        log.CountOf(log.Frame(), name, "VRAM: MB held", static_cast<double>(held.first) / 1e6);
        log.CountOf(log.Frame(), name, "VRAM: pieces held", held.second);
    }
}

}  // namespace se::vkgl
#endif
