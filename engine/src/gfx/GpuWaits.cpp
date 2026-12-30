#include "engine/gfx/GpuWaits.h"

#include <algorithm>

namespace se::vkgl {
namespace {

constexpr uint32_t kMostParts = 128;  // past them a picture is taken as a whole

constexpr uint32_t Bit(Use u) { return 1u << static_cast<int>(u); }

template <class F>
void EachPart(PictureTrack& t, const Part& p, F&& f) {
    const uint32_t level = std::min(p.level, t.levels - 1), levels = std::min(p.levels, t.levels - level);
    const uint32_t layer = std::min(p.layer, t.layers - 1), layers = std::min(p.layers, t.layers - layer);
    for (uint32_t l = level; l < level + levels; ++l)
        for (uint32_t y = layer; y < layer + layers; ++y) f(t.parts[l * t.layers + y]);
}

bool IsAll(const PictureTrack& t, const Part& p) { return p.level == 0 && p.levels >= t.levels && p.layer == 0 && p.layers >= t.layers; }

}  // namespace

PictureTrack PictureTrack::Of(uint32_t levels, uint32_t layers) {
    PictureTrack t;
    t.levels = std::max(levels, 1u);
    t.layers = std::max(layers, 1u);
    return t;
}

void GpuWaits::Behind(const Track::Numbers& done, Use as) {
    const int to = static_cast<int>(as);
    for (int from = 0; from < kUses; ++from) {
        if (done[from] <= ready_[from][to]) continue;
        if (inScope_ && done[from] == now_) continue;  // (by the scope it is drawn in: GL promises nothing there)
        if (overlap_ && as == Use::Compute && from == to && done[from] > overlapFrom_) continue;
        due_.from |= 1u << from;
        due_.to |= Bit(as);
    }
}

void GpuWaits::BehindWrites(PictureTrack& t, const Part& p, Use as) {
    if (t.last <= floor_) return;
    if (t.parts.empty()) Behind(t.wrote, as);
    else EachPart(t, p, [&](const Track::Numbers& wrote) { Behind(wrote, as); });
}

void GpuWaits::BehindReads(const Track& t, Use as) {
    if (t.live) Behind(t.read, as);
    else if (t.touched) Behind(did_, as);  // (nobody noted who reads it)
}

void GpuWaits::Read(Track& t, Use as) {
    if (t.last > floor_) Behind(t.wrote, as);
    if (t.live) reads_.push_back({&t, as});
    else t.touched = true;
}

void GpuWaits::Read(PictureTrack& t, const Part& p, Use as) {
    BehindWrites(t, p, as);
    if (t.live) reads_.push_back({&t, as});
    else t.touched = true;
}

void GpuWaits::Write(Track& t, Use as) {
    if (t.last > floor_) Behind(t.wrote, as);
    BehindReads(t, as);
    writes_.push_back({&t, nullptr, {}, as});
}

void GpuWaits::Write(PictureTrack& t, const Part& p, Use as) {
    BehindWrites(t, p, as);
    BehindReads(t, as);
    writes_.push_back({&t, &t, p, as});
}

// The scope's own number hides who wrote its targets before, and its draws may sample them: the depth they test, or, of a
// picture taken as a whole, another level. So the scope waits as those too.
void GpuWaits::DrawInto(PictureTrack& t, const Part& p, bool depth) {
    Write(t, p, Use::Target);
    if (!depth && (IsAll(t, p) || !t.parts.empty())) return;
    BehindWrites(t, p, Use::Vertex);
    BehindWrites(t, p, Use::Fragment);
}

void GpuWaits::AfterAllWrites(Use as) {
    Track::Numbers wrote{};
    for (Use from : {Use::Vertex, Use::Fragment, Use::Compute, Use::Copy}) wrote[static_cast<int>(from)] = did_[static_cast<int>(from)];
    Behind(wrote, as);
}

void GpuWaits::Forget() {
    due_ = {};
    reads_.clear();
    writes_.clear();
}

GpuWaits::Wait GpuWaits::Next(std::initializer_list<Use> does) {
    const Wait wait = due_;
    for (int from = 0; from < kUses; ++from)
        for (int to = 0; to < kUses; ++to)
            if ((wait.from >> from & 1u) && (wait.to >> to & 1u)) ready_[from][to] = now_;
    due_ = {};
    ++now_;
    for (Use u : does) did_[static_cast<int>(u)] = now_;
    Note();
    return wait;
}

GpuWaits::Wait GpuWaits::OpenScope() {
    const Wait wait = Next({Use::Args, Use::Vertex, Use::Fragment, Use::Target});
    inScope_        = true;
    return wait;
}

void GpuWaits::NoteWrite(const Writing& x) {
    const int as = static_cast<int>(x.as);
    if (x.picture) {
        PictureTrack& t = *x.picture;
        if (t.parts.empty() && !IsAll(t, x.part) && t.levels * t.layers <= kMostParts) t.parts.assign(t.levels * t.layers, t.wrote);
        if (!t.parts.empty()) EachPart(t, x.part, [&](Track::Numbers& wrote) { wrote[as] = now_; });
    }
    x.track->wrote[as] = x.track->last = now_;
    x.track->touched                   = true;
    if (x.as != Use::Copy) x.track->live = true;
}

void GpuWaits::Note() {
    for (const Reading& r : reads_) r.track->read[static_cast<int>(r.as)] = now_;
    for (const Writing& x : writes_) NoteWrite(x);
    reads_.clear();
    writes_.clear();
}

void GpuWaits::Overlap(bool on) {
    overlap_     = on;
    overlapFrom_ = now_;
}

void GpuWaits::AllDone() {
    floor_ = now_;
    due_   = {};
    for (auto& row : ready_) std::fill(std::begin(row), std::end(row), now_);
}

}  // namespace se::vkgl
