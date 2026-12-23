#pragma once
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "engine/lightbake/Aside.h"

namespace se::bake {

// body(i) for i in 0 .. count, in any order, on every core. Throws when the bake is told to stop (Aside).
template <class Body>
void Parallel(size_t count, const Body& body, size_t piece = 64) {
    std::atomic<size_t>      next = 0;
    std::vector<std::thread> threads;
    const auto*              stop = Aside::Current();
    const auto               run  = [&] {
        for (size_t first; !(stop && *stop) && (first = next.fetch_add(piece)) < count;)
            for (size_t i = first; i < std::min(count, first + piece); ++i) body(i);
    };
    for (size_t i = 1; i < std::min<size_t>(std::max(1u, std::thread::hardware_concurrency()), (count + piece - 1) / piece); ++i) threads.emplace_back([&] { Aside::Join(stop), run(); });
    run();
    for (std::thread& t : threads) t.join();
    Aside::Check();
}

// Gives the memory back: `list = {}` only empties it.
template <class T>
void Drop(std::vector<T>& list) {
    std::vector<T>().swap(list);
}

}  // namespace se::bake
