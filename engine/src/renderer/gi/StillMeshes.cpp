#include "engine/renderer/gi/StillMeshes.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <gtc/matrix_transform.hpp>

namespace se::gi {

namespace {

constexpr uint64_t kSeed       = 1469598103934665603ull;
constexpr float    kPanelHalf  = 0.15f;  // m
constexpr float    kBoxHalf    = 0.35f, kGlowingHalf = 0.05f;
constexpr float    kMoverReach = 30.0f;

uint64_t Mix(uint64_t h, const float* of, int count) {
    for (int i = 0; i < count; ++i) h = (h ^ std::bit_cast<uint32_t>(of[i])) * 1099511628211ull;
    return h;
}

bool SwitchedOff(const char* name) {
    const char* v = std::getenv(name);
    return v && v[0] == '0';
}

// SE_GI_BY_PLACE=0: each level of detail a thing of its own, for checks.
bool ByPlace() {
    static const bool on = !SwitchedOff("SE_GI_BY_PLACE");
    return on;
}

}  // namespace

bool StillMeshes::MoversOn() {
    static const bool on = !SwitchedOff("SE_GI_MOVERS");
    return on;
}

StillMeshes::PerFrame::Slot& StillMeshes::PerFrame::Find(uint64_t key) {
    const size_t mask = slots_.size() - 1;
    size_t       i    = (key ^ (key >> 32)) & mask;
    while (slots_[i].frame != 0 && slots_[i].key != key) i = (i + 1) & mask;
    return slots_[i];
}

// Twice the room, or the same without what is no longer asked for.
void StillMeshes::PerFrame::Grow(uint32_t frame) {
    std::vector<Slot> old;
    old.swap(slots_);
    const auto   lives = [&](const Slot& s) { return s.frame != 0 && s.frame + 1 >= frame; };
    const size_t kept  = static_cast<size_t>(std::count_if(old.begin(), old.end(), lives));
    slots_.resize(std::bit_ceil(std::max<size_t>(1024, 4 * kept)));
    used_ = kept;
    for (const Slot& s : old)
        if (lives(s)) Find(s.key) = s;
}

StillMeshes::PerFrame::Slot& StillMeshes::PerFrame::At(uint64_t key, uint32_t frame) {
    if (2 * (used_ + 1) > slots_.size()) Grow(frame);
    Slot& s = Find(key);
    if (s.frame == frame) return s;
    if (s.frame == 0) ++used_;
    s = {key, frame, s.frame != 0 && s.frame + 1 == frame ? s.now : int16_t{-1}, -1};
    return s;
}

StillMeshes::Track& StillMeshes::TrackOf(const void* mesh) {
    if (tracked_ && trackedMesh_ == mesh) return *tracked_;
    Track& t = tracks_[mesh];
    if (t.frame != frame_) {
        t.was.swap(t.now);
        t.now.clear();
        if (t.frame + 1 != frame_) t.was.clear();
        t.frame = frame_;
        ++meshesSeen_;
    }
    trackedMesh_ = mesh, tracked_ = &t;
    return t;
}

void StillMeshes::Begin(const glm::vec3& eye, std::vector<VoxelLighting::Mover>& movers) {
    ++frame_;
    eye_        = eye;
    opened_     = placedLast_ == 0 && placed_ > 0;
    placedLast_ = placed_, placed_ = 0, meshesSeen_ = 0;
    signature_  = 0;
    meshes_.clear();
    movers_.swap(movers);
    movers.clear();
}

bool StillMeshes::Yields(const glm::mat4& box) const { return std::find(yields_.begin(), yields_.end(), box) != yields_.end(); }

// Whether the copy is given to the rays as a box instead.
bool StillMeshes::AsBox(const Shape& shape, const Look& look, const Stood* was, Stood& is, bool moved) {
    const glm::vec3 mid = 0.5f * (shape.Lo + shape.Hi), half = 0.5f * (shape.Hi - shape.Lo);
    const glm::vec3 size(half.x * glm::length(glm::vec3(is.world[0])), half.y * glm::length(glm::vec3(is.world[1])), half.z * glm::length(glm::vec3(is.world[2])));
    const float     least = std::min({size.x, size.y, size.z}), most = std::max({size.x, size.y, size.z}), middle = size.x + size.y + size.z - least - most;
    if (middle < (glm::dot(look.Glow, look.Glow) > 0.0f ? kGlowingHalf : kBoxHalf)) return false;
    if (glm::distance(glm::vec3(is.world * glm::vec4(mid, 1.0f)), eye_) >= kMoverReach) return false;
    const glm::mat4 box   = glm::translate(glm::mat4(1.0f), mid) * glm::scale(glm::mat4(1.0f), glm::max(half, glm::vec3(1e-3f)));
    const bool      panel = least <= kPanelHalf;
    is.moves              = is.moves || (panel && !Yields(is.world * box));
    if (!is.moves) return false;
    movers_.push_back({is.world * box, (was ? was->world : is.world) * box, moved, panel, is.frames >= kRest, glm::min(look.Albedo, glm::vec3(1.0f)), look.Glow});
    return true;
}

void StillMeshes::Add(const Shape& shape, const Look& look, const glm::mat4& world, const glm::vec4& sphere) {
    Track&       track  = TrackOf(shape.Of);
    const size_t turn   = track.now.size();
    const Stood* was    = turn < track.was.size() ? &track.was[turn] : nullptr;
    const bool   stayed = was && was->world == world;
    Stood        is{world, stayed ? was->place : Mix(kSeed, &world[0][0], 16), 0, false};

    PerFrame::Slot& place = places_.At(is.place, frame_);
    const int       since = !ByPlace() || place.last < 0 ? 0 : opened_ ? kStill : std::min(place.last + 1, kStill);
    // (Another copy's place, where that one stood already: the batch's order has changed, nothing moved.)
    if (!stayed && since >= kStill) was = nullptr;
    const bool moved = was && !stayed;
    is.frames        = stayed ? std::min(was->frames + 1, kRest) : 0;
    is.moves         = moved || (was && was->moves && is.frames < kRest);
    const bool boxed = ((was && was->moves) || is.moves) && MoversOn() && shape.Bounded && AsBox(shape, look, was, is, moved);
    track.now.push_back(is);
    if (boxed) return;

    const int still = std::max(is.frames, since);
    if (place.now < 0) ++placed_;
    place.now = std::max(place.now, static_cast<int16_t>(std::min(still, kStill)));
    if (still < kStill) return;
    VoxelLighting::PlainMesh& m = meshes_.emplace_back(shape.Buffers);
    m.World  = world;
    m.Albedo = glm::dot(look.Albedo, look.Albedo) < 1e-4f ? glm::vec3(0.5f) : glm::min(look.Albedo, glm::vec3(1.0f));
    m.Glow   = look.Glow;
    m.Sphere = sphere;
    // (With its colour and glow: changed in place, the voxels kept sending the old light.)
    m.Id = Mix(Mix(is.place, &m.Albedo[0], 3), &m.Glow[0], 3);
    PerFrame::Slot& counted = counted_.At(m.Id, frame_);
    if (!ByPlace() || counted.now < 0) signature_ += m.Id;
    counted.now = 1;
}

void StillMeshes::End() {
    const auto away = [&](const VoxelLighting::Mover& m) { return glm::distance(glm::vec3(m.Box[3]), eye_); };
    std::stable_sort(movers_.begin(), movers_.end(), [&](const auto& a, const auto& b) { return a.Rests != b.Rests ? b.Rests : away(a) < away(b); });
    // (Two places are kept free for what begins to move: the furthest of those at rest yield.)
    yields_.clear();
    for (size_t i = VoxelLighting::kMaxMovers - 2; i < movers_.size(); ++i)
        if (movers_[i].Rests) yields_.push_back(movers_[i].Box);
    trackedMesh_ = nullptr, tracked_ = nullptr;
    if (tracks_.size() > 2 * meshesSeen_ + 64) std::erase_if(tracks_, [&](const auto& t) { return t.second.frame != frame_; });
}

}  // namespace se::gi
