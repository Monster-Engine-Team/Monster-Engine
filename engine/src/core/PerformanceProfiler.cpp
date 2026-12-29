#include "engine/core/PerformanceProfiler.h"

namespace se {

PerformanceProfiler& PerformanceProfiler::Get() {
    static PerformanceProfiler instance;
    return instance;
}

}  // namespace se
