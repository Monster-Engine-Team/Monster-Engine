#include "engine/renderer/MotionTracker.h"

#include <cstring>
#include <unordered_map>

namespace se {

namespace {

uint64_t Hash(uint64_t key, const glm::mat4& m) {
    uint32_t bits[16];
    std::memcpy(bits, &m[0][0], sizeof bits);
    uint64_t h = 1469598103934665603ull ^ key;
    for (uint32_t b : bits) h = (h ^ b) * 1099511628211ull;
    return h;
}

bool Same(const glm::mat4& a, const glm::mat4& b) { return std::memcmp(&a[0][0], &b[0][0], sizeof(glm::mat4)) == 0; }

float Apart2(const glm::mat4& a, const glm::mat4& b) {
    const glm::vec3 d = glm::vec3(a[3]) - glm::vec3(b[3]);
    return glm::dot(d, d);
}

}  // namespace

void MotionTracker::Begin(size_t things, size_t same) {
    same_ = same;
    if (same == 0) last_.swap(now_), now_.clear();
    else last_.assign(now_.begin() + static_cast<std::ptrdiff_t>(same), now_.end()), now_.resize(same);
    now_.resize(things), was_.clear(), moved_.clear();
    movedCount_ = 0, ++frame_;
}

void MotionTracker::Add(uint64_t key, const glm::mat4& world, uint32_t tag) { now_.push_back({key, world, tag, frame_}); }

void MotionTracker::Match() {
    was_.assign(now_.size() - same_, -1);
    moved_.assign(now_.size() - same_, 0);
    taken_.assign(last_.size(), 0);
    const size_t lasts = same_ + last_.size();
    auto take = [&](size_t i, size_t j, bool moved) {
        was_[i - same_] = static_cast<int>(j), taken_[j - same_] = 1, moved_[i - same_] = moved ? 1 : 0;
        if (moved) ++movedCount_;
        else now_[i].Since = Last(j).Since;
    };
    // Most stand still and come in the same order: told without a table.
    std::vector<uint32_t> left;
    for (size_t i = same_; i < now_.size(); ++i) {
        if (i < lasts && Last(i).Key == now_[i].Key && Same(Last(i).World, now_[i].World)) take(i, i, false);
        else left.push_back(static_cast<uint32_t>(i));
    }
    if (left.empty() || last_.empty()) return;
    // The same transform further up or down the list (what is off the screen is not always there).
    std::unordered_multimap<uint64_t, uint32_t> still;
    for (size_t j = same_; j < lasts; ++j)
        if (!taken_[j - same_]) still.emplace(Hash(Last(j).Key, Last(j).World), static_cast<uint32_t>(j));
    size_t kept = 0;
    for (uint32_t i : left) {
        bool       found = false;
        const auto range = still.equal_range(Hash(now_[i].Key, now_[i].World));
        for (auto it = range.first; it != range.second && !found; ++it) {
            const uint32_t j = it->second;
            if (taken_[j - same_] || Last(j).Key != now_[i].Key || !Same(Last(j).World, now_[i].World)) continue;
            take(i, j, false), found = true;
        }
        if (!found) left[kept++] = i;
    }
    left.resize(kept);
    // What moved: at the same place in the list and close by, else the nearest left of its mesh.
    std::unordered_map<uint64_t, std::vector<uint32_t>> rest;
    kept = 0;
    for (uint32_t i : left) {
        if (i < lasts && !taken_[i - same_] && Last(i).Key == now_[i].Key && Apart2(Last(i).World, now_[i].World) < 0.09f) take(i, i, true);
        else left[kept++] = i;
    }
    left.resize(kept);
    if (left.empty()) return;
    for (size_t j = same_; j < lasts; ++j)
        if (!taken_[j - same_]) rest[Last(j).Key].push_back(static_cast<uint32_t>(j));
    for (uint32_t i : left) {
        const auto it = rest.find(now_[i].Key);
        if (it == rest.end()) continue;
        float    best = kReach * kReach;
        uint32_t at   = UINT32_MAX;
        for (uint32_t j : it->second) {
            if (taken_[j - same_]) continue;
            const float d = Apart2(Last(j).World, now_[i].World);
            if (d < best) best = d, at = j;
        }
        if (at != UINT32_MAX) take(i, at, true);
    }
}

}  // namespace se
