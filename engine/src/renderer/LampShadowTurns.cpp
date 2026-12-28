#include "engine/renderer/LampShadowTurns.h"

#include <algorithm>

namespace se {

namespace {

constexpr float kTurnSeconds = 0.25f;  // a whole shadow's fade: about the time of a glance, so that it is not seen to blink
constexpr float kSameLamp    = 0.5f;   // metres a lamp may have gone in a frame: a car's at 30 m/s and 60 frames a second

}  // namespace

// The list is made anew each frame: a lamp is known by its place in it if it still stands about there, else by standing nearest.
void LampShadowTurns::Follow(const std::vector<glm::vec3>& places) {
    std::vector<bool> taken(places.size(), false);
    for (size_t h = 0; h < held_.size(); ++h) {
        int   found = -1;
        float least = kSameLamp;
        for (int i = 0; i < static_cast<int>(places.size()); ++i) {
            const float away = glm::length(places[static_cast<size_t>(i)] - at_[h]);
            if (taken[static_cast<size_t>(i)] || away > least) continue;
            if (away == least && i != held_[h].light) continue;  // (two in one fitting: the one it was)
            least = away, found = i;
        }
        held_[h].light = found;
        if (found >= 0) taken[static_cast<size_t>(found)] = true, at_[h] = places[static_cast<size_t>(found)];
    }
}

const std::vector<LampShadowTurns::Lamp>& LampShadowTurns::Settle(const std::vector<Lamp>& wanted, const std::vector<glm::vec3>& places, int most, float seconds) {
    const float step = std::clamp(seconds / kTurnSeconds, 0.0f, 1.0f);
    const bool  full = static_cast<int>(wanted.size()) >= most;
    Follow(places);
    std::vector<Lamp>      next;
    std::vector<glm::vec3> at;
    const auto             keep = [&](const Lamp& lamp) { next.push_back(lamp), at.push_back(places[static_cast<size_t>(lamp.light)]); };
    for (const Lamp& h : held_) {
        if (h.light < 0) continue;
        const auto  asked = std::find_if(wanted.begin(), wanted.end(), [&](const Lamp& w) { return w.light == h.light; });
        const float aim   = asked != wanted.end() ? asked->fade : 0.0f;
        const float fade  = h.fade + std::clamp(aim - h.fade, -step, step);
        // (Not asked for with maps to spare: it lights nothing in view any more, and may go at once.)
        if (asked != wanted.end() || (full && fade > 0.0f)) keep({h.light, fade});
    }
    for (const Lamp& w : wanted) {
        const bool has = std::any_of(next.begin(), next.end(), [&](const Lamp& n) { return n.light == w.light; });
        if (!has && static_cast<int>(next.size()) < most) keep({w.light, full_ ? std::min(step, w.fade) : w.fade});
    }
    held_ = std::move(next), at_ = std::move(at), full_ = full;
    return held_;
}

}  // namespace se
