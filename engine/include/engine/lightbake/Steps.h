#pragma once
// Work for the card cut in dispatches.
#include <algorithm>
#include <cstdint>

namespace se::bake::gpu {

// Cuts slots x paths in dispatches of about `goal` seconds. `rate` is the paths a second, learnt on
// the way. run(first slot, slots, first path, paths) sends one and answers the seconds it took.
template <class F>
void InSteps(uint32_t slots, uint32_t firstPath, uint32_t paths, double goal, double& rate, F run) {
    constexpr double kLeast = 64.0;  // slots under this cost as much as this many
    for (uint32_t done = 0; done < paths;) {
        const uint32_t chunk = static_cast<uint32_t>(std::clamp(rate * goal / slots, 1.0, double(paths - done)));
        for (uint32_t first = 0; first < slots;) {
            const uint32_t span    = static_cast<uint32_t>(std::min(std::max(rate * goal / chunk, kLeast), double(slots - first)));
            const double   seconds = run(first, span, firstPath + done, chunk);
            const double   seen    = double(span) * chunk / std::max(seconds, 1e-6);
            rate                   = std::clamp(seen, rate * 0.1, rate * 4.0);
            first += span;
        }
        done += chunk;
    }
}

}  // namespace se::bake::gpu
