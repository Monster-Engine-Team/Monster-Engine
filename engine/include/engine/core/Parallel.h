#pragma once
// Parallel.h - A loop of a frame shared between the processor's cores (the caller waits for all of it).
#include <algorithm>
#include <array>
#include <cstddef>
#include <execution>
#include <mutex>
#include <thread>

namespace se {

// f(from, to) over [0, count) in runs of at least `least`: fewer than two of them are done here, at once.
template <typename F>
void ForRuns(size_t count, size_t least, F&& f) {
    struct Run {
        size_t from, to;
    };
    constexpr size_t kMostRuns = 16;
    static const size_t cores  = std::max<size_t>(std::thread::hardware_concurrency() / 2, 1);
    const size_t        runs   = std::min({kMostRuns, cores, count / std::max<size_t>(least, 1)});
    if (runs < 2) {
        if (count > 0) f(size_t(0), count);
        return;
    }
    std::array<Run, kMostRuns> all;
    for (size_t r = 0; r < runs; ++r) all[r] = {count * r / runs, count * (r + 1) / runs};
    std::for_each(std::execution::par, all.begin(), all.begin() + static_cast<std::ptrdiff_t>(runs), [&](const Run& r) { f(r.from, r.to); });
}

// The sum of what f(from, to) gives for each run (as ForRuns); T has +=.
template <typename T, typename F>
T SumRuns(size_t count, size_t least, F&& f) {
    T          sum{};
    std::mutex lock;
    ForRuns(count, least, [&](size_t from, size_t to) {
        const T              part = f(from, to);
        const std::lock_guard g(lock);
        sum += part;
    });
    return sum;
}

}  // namespace se
