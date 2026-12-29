#pragma once
/**
 * Heap - what goes through operator new: how much each thread asked for, always, and with SE_MEMORY_LOG=1 who holds the
 * memory now (a run several times slower to load). What third-party C code takes with malloc is not seen here.
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace se::perf {

struct HeapUse {
    uint64_t allocations = 0, bytes = 0;
};
HeapUse HeapUseOfThisThread();  // since it began

struct HeapHolder {
    std::string name;
    uint64_t    allocations = 0, bytes = 0;
};
// The functions that hold most, the largest first; empty without SE_MEMORY_LOG=1.
std::vector<HeapHolder> HeapHolders(size_t most);

// The process's own memory in MB, as Windows counts it (0: not known).
double ProcessMegabytes();

}  // namespace se::perf
