#include "engine/renderer/LensSystem.h"

#include <algorithm>
#include <cmath>

namespace se {

namespace {

constexpr float kCoatingIndex = 1.38f;                         // magnesium fluoride, the usual single layer
const glm::vec3 kWavelengths(0.610f, 0.550f, 0.465f);          // micrometres, the middles of what red, green and blue see
constexpr float kCoatingsFor[] = {0.55f, 0.50f, 0.60f, 0.45f};  // the wavelength each surface's layer is a quarter of, in turn

// Straight on, of a layer a quarter of `tuned` thick between two media (Born and Wolf, "Principles of Optics", 1.6.4).
float CoatedMirror(float before, float after, float tuned, float wavelength) {
    const float in = (before - kCoatingIndex) / (before + kCoatingIndex), out = (kCoatingIndex - after) / (kCoatingIndex + after);
    const float turn = std::cos(3.14159265f * tuned / wavelength), both = in * in + out * out + 2.0f * in * out * turn;
    return both / (1.0f + in * in * out * out + 2.0f * in * out * turn);
}

}  // namespace

RayMatrix Then(const RayMatrix& b, const RayMatrix& a) {
    return {b.hh * a.hh + b.hs * a.sh, b.hh * a.hs + b.hs * a.ss, b.sh * a.hh + b.ss * a.sh, b.sh * a.hs + b.ss * a.ss};
}

LensSystem LensSystem::DoubleGauss(float iris) {
    return LensSystem({{29.475f, 3.76f, 1.67f, 12.6f},
                       {84.83f, 0.12f, 1.0f, 12.6f},
                       {19.275f, 4.025f, 1.67f, 11.5f},
                       {40.77f, 3.275f, 1.699f, 11.5f},
                       {12.75f, 5.705f, 1.0f, 9.0f},
                       {0.0f, 4.5f, 1.0f, 8.55f * iris},
                       {-14.495f, 1.18f, 1.603f, 8.5f},
                       {40.77f, 6.065f, 1.658f, 10.0f},
                       {-20.385f, 0.19f, 1.0f, 10.0f},
                       {437.065f, 3.22f, 1.717f, 10.0f},
                       {-39.73f, 0.0f, 1.0f, 10.0f}});
}

LensSystem::LensSystem(std::vector<LensSurface> surfaces) : surfaces_(std::move(surfaces)) {
    RayMatrix all;
    for (int i = 0; i < static_cast<int>(surfaces_.size()); ++i) {
        all = Then(Bend(i, true), all);
        if (surfaces_[i].radius == 0.0f) pupil_ = surfaces_[i].halfWidth / static_cast<float>(std::abs(all.hh));
        all = Then(Gap(i), all);
    }
    // Light from far away, level with the axis, meets it here.
    focal_  = static_cast<float>(-1.0 / all.sh);
    sensor_ = static_cast<float>(-all.hh / all.sh);
}

// Backwards the light meets each surface from its other side: its radius turns sign.
RayMatrix LensSystem::Bend(int i, bool onwards) const {
    const float radius = surfaces_[i].radius;
    if (radius == 0.0f) return {};
    const double from = onwards ? IndexBefore(i) : surfaces_[i].index, to = onwards ? surfaces_[i].index : IndexBefore(i);
    return {1.0, 0.0, -(to - from) / (to * (onwards ? radius : -radius)), from / to};
}

RayMatrix LensSystem::Mirror(int i, bool onwards) const {
    const double radius = onwards ? surfaces_[i].radius : -surfaces_[i].radius;
    return {1.0, 0.0, 2.0 / radius, 1.0};
}

RayMatrix LensSystem::Gap(int i) const { return {1.0, surfaces_[i].gap, 0.0, 1.0}; }

glm::vec3 LensSystem::MirroredShare(int i) const {
    const float before = IndexBefore(i), after = surfaces_[i].index;
    if (before > 1.0f && after > 1.0f) return glm::vec3((before - after) * (before - after) / ((before + after) * (before + after)));  // cemented: no layer
    const float tuned = kCoatingsFor[i % 4];
    return {CoatedMirror(before, after, tuned, kWavelengths.r), CoatedMirror(before, after, tuned, kWavelengths.g), CoatedMirror(before, after, tuned, kWavelengths.b)};
}

LensGhost LensSystem::Ghost(int first, int second) const {
    LensGhost                       ghost;
    std::vector<LensGhost::Opening> passed;
    RayMatrix                       way;
    ghost.first = first, ghost.second = second;
    const auto meet = [&](int i) {
        passed.push_back({static_cast<float>(way.hh), static_cast<float>(way.hs), surfaces_[i].halfWidth, surfaces_[i].radius == 0.0f});
    };
    const int count = static_cast<int>(surfaces_.size());
    for (int i = 0; i < second; ++i) meet(i), way = Then(Gap(i), Then(Bend(i, true), way));
    meet(second), way = Then(Mirror(second, true), way);
    for (int i = second - 1; i > first; --i) way = Then(Gap(i), way), meet(i), way = Then(Bend(i, false), way);
    way = Then(Gap(first), way), meet(first), way = Then(Mirror(first, false), way);
    way = Then(Gap(first), way);
    for (int i = first + 1; i < count; ++i) {
        meet(i), way = Then(Bend(i, true), way);
        if (i + 1 < count) way = Then(Gap(i), way);
    }
    way = Then({1.0, sensor_, 0.0, 1.0}, way);
    ghost.onSensor[0] = static_cast<float>(way.hh), ghost.onSensor[1] = static_cast<float>(way.hs);
    // The openings that let the narrowest bundle in, narrowest first; the iris wherever it stands among them.
    const auto bundle = [](const LensGhost::Opening& o) { return o.halfWidth / std::max(std::abs(o.fromHeight), 1e-6f); };
    std::stable_sort(passed.begin(), passed.end(), [&](const auto& a, const auto& b) { return bundle(a) < bundle(b); });
    ghost.openingCount = std::min<int>(static_cast<int>(ghost.openings.size()), static_cast<int>(passed.size()));
    std::copy_n(passed.begin(), ghost.openingCount, ghost.openings.begin());
    ghost.passed = MirroredShare(first) * MirroredShare(second);
    return ghost;
}

std::vector<LensGhost> LensSystem::Ghosts(float sensorHalfDiagonal, int most) const {
    std::vector<std::pair<float, LensGhost>> ranked;
    const int                                count = static_cast<int>(surfaces_.size());
    for (int first = 0; first < count; ++first)
        for (int second = first + 1; second < count; ++second) {
            if (surfaces_[first].radius == 0.0f || surfaces_[second].radius == 0.0f) continue;
            LensGhost   ghost  = Ghost(first, second);
            const auto& o      = ghost.openings[0];
            const float bundle = o.halfWidth / std::max(std::abs(o.fromHeight), 1e-6f), size = bundle * std::abs(ghost.onSensor[0]);
            const float seen   = std::min(1.0f, sensorHalfDiagonal / std::max(size, 1e-3f));  // a wide veil: only what falls on the sensor
            ranked.emplace_back(bundle * bundle * seen * seen * glm::dot(ghost.passed, glm::vec3(1.0f / 3.0f)), ghost);
        }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<LensGhost> out;
    for (const auto& [share, ghost] : ranked)
        if (static_cast<int>(out.size()) < most) out.push_back(ghost);
    return out;
}

}  // namespace se
