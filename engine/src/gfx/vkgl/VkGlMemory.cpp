// What the GL-on-Vulkan backend's pictures and buffers take of the card's memory.
#if SE_HAS_VULKAN
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "VkGlCore.h"

namespace se::vkgl {

namespace {
std::atomic<uint64_t> g_used{0}, g_budget{0};  // (written by the backend's thread, read by any)
}

void AskMemoryBudget() {
    constexpr uint64_t kEvery = 16;  // frames: the driver's answer takes a call into the system
    if (g->frameSerial % kEvery != 1) return;
    vmaSetCurrentFrameIndex(g->vma, static_cast<uint32_t>(g->frameSerial));
    VmaBudget                               budgets[VK_MAX_MEMORY_HEAPS] = {};
    const VkPhysicalDeviceMemoryProperties* memory                       = nullptr;
    vmaGetHeapBudgets(g->vma, budgets);
    vmaGetMemoryProperties(g->vma, &memory);
    // The largest heap on the card. (A small second one, on cards without the whole of it in the CPU's reach, is a window into it.)
    uint32_t best = VK_MAX_MEMORY_HEAPS;
    for (uint32_t i = 0; i < memory->memoryHeapCount; ++i)
        if ((memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && (best == VK_MAX_MEMORY_HEAPS || memory->memoryHeaps[i].size > memory->memoryHeaps[best].size)) best = i;
    if (best == VK_MAX_MEMORY_HEAPS) return;
    g_used.store(budgets[best].usage, std::memory_order_relaxed);
    g_budget.store(budgets[best].budget, std::memory_order_relaxed);
}

MemoryUse MemoryBudget() { return {g_used.load(std::memory_order_relaxed), g_budget.load(std::memory_order_relaxed)}; }

// SE_VK_MEMORY=<frame>: at that frame, what holds the card's memory, the like added up, the most first.
void PrintMemory() {
    static const uint64_t asked = [] {
        const char* v = std::getenv("SE_VK_MEMORY");
        return v ? std::strtoull(v, nullptr, 10) : 0ull;
    }();
    if (asked == 0 || g->frameSerial != asked) return;
    struct Held {
        double megabytes = 0.0;
        int    count     = 0;
    };
    std::map<std::string, Held> held;
    double                      whole = 0.0;
    auto                        add   = [&](const std::string& what, VmaAllocation from) {
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(g->vma, from, &info);
        const double mb = static_cast<double>(info.size) / (1024.0 * 1024.0);
        held[what].megabytes += mb, ++held[what].count, whole += mb;
    };
    char what[160];
    for (const auto& [name, t] : g->textures) {
        if (!t->alloc) continue;
        std::snprintf(what, sizeof what, "picture %ux%ux%u, %u layers, %u levels, format %x %s", t->width, t->height, t->depth, t->layers, t->levels,
                      t->internalFormat, t->name.c_str());
        add(what, t->alloc);
    }
    for (const auto& [name, b] : g->buffers) {
        if (!b->ownAlloc) continue;
        if (b->size < (1u << 20)) {
            std::snprintf(what, sizeof what, "buffers under 1 MB");
        } else {
            std::snprintf(what, sizeof what, "buffer of %.1f MB", static_cast<double>(b->size) / (1024.0 * 1024.0));
        }
        add(what, b->ownAlloc);
    }
    std::vector<std::pair<std::string, Held>> most(held.begin(), held.end());
    std::sort(most.begin(), most.end(), [](const auto& a, const auto& b) { return a.second.megabytes > b.second.megabytes; });
    std::printf("## vk memory: %.0f MB\n", whole);
    constexpr size_t kLines = 60;
    for (size_t i = 0; i < std::min(most.size(), kLines); ++i)
        std::printf("## vk memory: %7.1f MB in %4d: %s\n", most[i].second.megabytes, most[i].second.count, most[i].first.c_str());
    std::fflush(stdout);
}

}  // namespace se::vkgl
#endif
