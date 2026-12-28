#include "engine/core/Jobs.h"

#include <algorithm>

namespace se {

ThreadPool& LoadJobs() {
    static ThreadPool pool(std::max<size_t>(2, std::thread::hardware_concurrency() > 1 ? std::thread::hardware_concurrency() - 1 : 2), "loading");
    return pool;
}

}  // namespace se
