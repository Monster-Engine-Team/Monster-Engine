#include "engine/renderer/Wind.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <gtc/matrix_transform.hpp>

namespace se {

namespace {

constexpr float kPi        = 3.14159265f;
constexpr float kLeastWave = 0.02f;  // cycles a second: the slowest gust
constexpr float kMostWave  = 5.0f;   // ... and the fastest
constexpr float kHeight    = 10.0f;  // metres: where the wind's speed is told
constexpr float kRough =
    0.3f;  // metres, the ground's roughness length: country with trees and hedges
constexpr float kAir    = 1.2f;   // kg/m3
constexpr float kDrag =
    0.7f;  // of a crown's front in a light wind (Vollsinger et al., 2005: 0.5 to 1.1 at 4 m/s)
constexpr float kFolds =
    5.0f;  // m/s: a faster wind folds the leaves, and presses with its speed to the power
constexpr float kFolded  = 1.3f;    // ... 1.3, not 2 (Vogel, 1989)
constexpr float kStiff   = 8.0e9f;  // N/m2 along the grain of green wood
constexpr float kDamping = 0.1f;    // of the critical
constexpr float kMostBend =
    0.6f;  // radians from the foot to a tip, whatever the wind: past that a real one breaks
constexpr float kLeastOwn = 0.15f, kMostOwn = 4.0f;  // cycles a second

struct Waves {
    std::array<float, Wind::kWaves> frequency{}, strength{}, phase{}, phaseAcross{};
    Waves() {
        // Kaimal's spectrum at a middling speed; its shape hardly changes over the winds a tree
        // stands in.
        const float speed = 8.0f,
                    step  = std::pow(kMostWave / kLeastWave, 1.0f / (Wind::kWaves - 1));
        float sum         = 0.0f;
        for (int i = 0; i < Wind::kWaves; ++i) {
            // (Off the even steps, so that they do not come round together.)
            frequency[i] =
                kLeastWave * std::pow(step, static_cast<float>(i) +
                                                0.3f * std::sin(7.0f * static_cast<float>(i)));
            const float n = frequency[i] * kHeight / speed;
            const float s =
                105.0f * n /
                std::pow(1.0f + 33.0f * n, 5.0f / 3.0f);  // of a step in the frequency's logarithm
            strength[i]    = s, sum += s;
            phase[i]       = 2.0f * kPi * glm::fract(0.6180339887f * static_cast<float>(i + 1));
            phaseAcross[i] = 2.0f * kPi * glm::fract(0.4142135624f * static_cast<float>(i + 1));
        }
        const float all =
            1.0f /
            std::log(kHeight / kRough);  // the gusts' standard deviation, of the wind's speed
        for (float& s : strength) s = all * std::sqrt(2.0f * s / sum);
    }
};
const Waves& TheWaves() {
    static const Waves waves;
    return waves;
}

float Pressure(float speed) {
    const float at = std::min(speed, kFolds);
    return 0.5f * kAir * at * at * std::pow(std::max(speed / kFolds, 1.0f), kFolded);
}

}  // namespace

float& Wind::Speed() {
    static float speed = [] {
        const char* v = std::getenv("SE_WIND");
        return v && v[0] ? std::max(std::strtof(v, nullptr), 0.0f) : kBreeze;
    }();
    return speed;
}

float& Wind::Way() {
    static float way = 30.0f;
    return way;
}

float& Wind::StillUnder() {
    static float pixels = kStillUnder;
    return pixels;
}

glm::vec3 Wind::Direction() {
    return {std::cos(glm::radians(Way())), 0.0f, std::sin(glm::radians(Way()))};
}
float Wind::Frequency(int wave) {
    return TheWaves().frequency[static_cast<size_t>(wave)];
}
float Wind::Strength(int wave) {
    return TheWaves().strength[static_cast<size_t>(wave)];
}

float Wind::Phase(int wave) {
    return TheWaves().phase[static_cast<size_t>(wave)];
}
float Wind::PhaseAcross(int wave) {
    return TheWaves().phaseAcross[static_cast<size_t>(wave)];
}

PlantSway::PlantSway(std::vector<PlantBone> bones) : bones_(std::move(bones)) {
    const size_t           count = bones_.size();
    std::vector<float>     own(count);
    std::vector<glm::vec3> middle(count);
    for (size_t b = 0; b < count; ++b) own[b] = bones_[b].Carries;
    for (size_t b = 1; b < count; ++b)
        own[static_cast<size_t>(bones_[b].Parent)] -= bones_[b].Carries;
    std::vector<float> longest(count);
    std::vector<int>   depth(count, 1);
    for (size_t b = 1; b < count; ++b)
        depth[b] = depth[static_cast<size_t>(bones_[b].Parent)] + 1,
        most_    = std::min(most_, kMostBend / static_cast<float>(depth[b]));
    for (size_t b = 0; b < count; ++b) middle[b] = own[b] * glm::vec3(bones_[b].Sphere);
    beams_.resize(count), force_.resize(count);
    for (size_t b = count; b-- > 1;) {
        const PlantBone& bone   = bones_[b];
        const size_t     parent = static_cast<size_t>(bone.Parent);
        longest[b]              = std::max(
            longest[b], glm::length(glm::vec3(bone.Sphere) - bone.From) + 0.5f * bone.Sphere.w);
        longest[parent] =
            std::max(longest[parent], longest[b] + glm::length(bone.From - bones_[parent].From));
        middle[parent] += middle[b];
        const glm::vec3 arm = middle[b] / std::max(bone.Carries, 1e-9f) - bone.From;
        const float length = glm::length(bone.To - bone.From), r = std::max(bone.Radius, 0.002f);
        beams_[b].towards = glm::normalize(arm + glm::vec3(0.0f, 1e-6f, 0.0f));
        force_[b] =
            kDrag * bone.Front * glm::length(arm) * length / (kStiff * 0.25f * kPi * r * r * r * r);
        // Measured on conifers (Moore and Maguire, 2004), thickness in cm over the square of the
        // length.
        beams_[b].frequency =
            glm::clamp(0.0766f + 3.1219f * 200.0f * r / std::max(longest[b] * longest[b], 1e-4f),
                       kLeastOwn, kMostOwn);
    }
}

void PlantSway::Answer() {
    const Waves& waves = TheWaves();
    answered_          = Wind::Speed();
    answers_.assign(bones_.size() * Wind::kWaves, 0.0f);
    const float across = bones_.size() < 2 ? 0.0f : std::sqrt(bones_[1].Front);
    for (size_t b = 1; b < bones_.size(); ++b) {
        beams_[b].bend = force_[b] * Pressure(answered_);
        // Gusts smaller than the plant reach its branches one after another.
        const float late =
            glm::fract(0.6180339887f * static_cast<float>(b)) * across / std::max(answered_, 0.1f);
        for (int i = 0; i < Wind::kWaves; ++i) {
            const float               f = waves.frequency[i], r = f / beams_[b].frequency;
            const std::complex<float> spring =
                1.0f / std::complex<float>(1.0f - r * r, 2.0f * kDamping * r);
            // A gust smaller than what hangs from the bone presses on a part of it (Vickery, 1965).
            const float whole =
                1.0f /
                (1.0f + std::pow(2.0f * f * std::sqrt(bones_[b].Front) / std::max(answered_, 0.1f),
                                 4.0f / 3.0f));
            answers_[b * Wind::kWaves + i] = 2.0f * waves.strength[i] * whole * beams_[b].bend *
                                             spring * std::polar(1.0f, -2.0f * kPi * f * late);
        }
    }
}

float PlantSway::Reach() {
    if (answered_ == Wind::Speed()) return reach_;
    Answer();
    // Every wave at its most at once, and every bone before it turned the same way.
    std::vector<float> turns(bones_.size(), 0.0f), gusts(bones_.size(), 0.0f);
    reach_ = swing_ = 0.0f;
    for (size_t b = 1; b < bones_.size(); ++b) {
        float swing = 0.0f, power = 0.0f;
        for (int i = 0; i < Wind::kWaves; ++i) swing += std::abs(answers_[b * Wind::kWaves + i]), power += std::norm(answers_[b * Wind::kWaves + i]);
        // (Waves out of step with each other: two standard deviations of their sum, along the wind and across it.)
        gusts[b] = std::min(std::sqrt(2.0f * power * (1.0f + Wind::kAcross * Wind::kAcross)), most_);
        const float asked  = glm::length(glm::vec2(beams_[b].bend + swing, Wind::kAcross * swing));
        turns[b]           = most_ * std::tanh(asked / most_);
        const auto& sphere = bones_[b].Sphere;
        float       off = 0.0f, away = 0.0f;
        for (int up = static_cast<int>(b); up > 0; up = bones_[static_cast<size_t>(up)].Parent) {
            const float arm = glm::length(glm::vec3(sphere) - bones_[static_cast<size_t>(up)].From) + sphere.w;
            off += turns[static_cast<size_t>(up)] * arm, away += gusts[static_cast<size_t>(up)] * arm;
        }
        reach_ = std::max(reach_, off), swing_ = std::max(swing_, std::min(away, off));
    }
    return reach_;
}

float PlantSway::Swing() {
    Reach();
    return swing_;
}

void PlantSway::Write(std::vector<GpuBone>& out) {
    if (answered_ != Wind::Speed()) Reach();
    for (size_t b = 0; b < bones_.size(); ++b) {
        GpuBone g{glm::vec4(bones_[b].From, static_cast<float>(std::max(bones_[b].Parent, 0))),
                  glm::vec4(beams_[b].towards, beams_[b].bend)};
        for (int i = 0; i < Wind::kWaves; ++i) {
            const std::complex<float> a = answers_[b * Wind::kWaves + i];
            g.answers[i]                = {a.real(), a.imag()};
        }
        out.push_back(g);
    }
}

const std::vector<PlantSway::Beam>& PlantSway::Beams() {
    if (answered_ != Wind::Speed()) Reach();
    return beams_;
}

float PlantSway::Pose(const glm::mat4& world, double time, std::vector<glm::mat4>& pose) {
    if (answered_ != Wind::Speed()) Reach();
    const Waves&    waves = TheWaves();
    const glm::vec3 to    = Wind::Direction(), side(-to.z, 0.0f, to.x);
    const float     scale = glm::length(glm::vec3(world[0]));
    const glm::mat3 back  = glm::transpose(glm::mat3(world)) / std::max(scale * scale, 1e-12f);
    const glm::vec3 along = glm::normalize(back * to), across = glm::normalize(back * side);
    // The gusts travel with the wind.
    const double behind = time - glm::dot(glm::vec3(world[3]), to) / std::max(Wind::Speed(), Wind::kLeast);
    std::complex<float> gust[Wind::kWaves], gustAcross[Wind::kWaves];
    for (int i = 0; i < Wind::kWaves; ++i) {
        const float turn =
            static_cast<float>(std::fmod(behind * waves.frequency[i], 1.0)) * 2.0f * kPi;
        // (Across the wind two plants side by side do not feel the same.)
        const float beside = glm::dot(glm::vec3(world[3]), side) * waves.frequency[i] /
                             std::max(Wind::Speed(), Wind::kLeast);
        gust[i]       = std::polar(1.0f, turn + waves.phase[i] + 2.0f * kPi * beside);
        gustAcross[i] = std::polar(Wind::kAcross, turn + waves.phaseAcross[i] - 2.0f * kPi * beside);
    }
    pose.assign(bones_.size(), glm::mat4(1.0f));
    std::vector<float> turned(bones_.size(), 0.0f);
    float              furthest = 0.0f;
    for (size_t b = 1; b < bones_.size(); ++b) {
        const PlantBone& bone   = bones_[b];
        const size_t     parent = static_cast<size_t>(bone.Parent);
        float            on = beams_[b].bend, aside = 0.0f;
        for (int i = 0; i < Wind::kWaves; ++i) {
            const std::complex<float> a = answers_[b * Wind::kWaves + i];
            on += a.real() * gust[i].real() - a.imag() * gust[i].imag();
            aside += a.real() * gustAcross[i].real() - a.imag() * gustAcross[i].imag();
        }
        const glm::vec3  turn  = glm::cross(beams_[b].towards, on * along + aside * across);
        const float      asked = glm::length(turn), angle = most_ * std::tanh(asked / most_);
        const glm::mat4& from = pose[parent];
        if (angle > 1e-6f) {
            glm::mat4 own = glm::rotate(glm::mat4(1.0f), angle, turn / asked);
            own[3]        = glm::vec4(bone.From - glm::mat3(own) * bone.From, 1.0f);
            pose[b]       = from * own;
        } else {
            pose[b] = from;
        }
        turned[b] = turned[parent] + angle;
        // (Near its foot a point still goes with the parent.)
        const glm::vec4 middle(glm::vec3(bone.Sphere), 1.0f);
        const auto      off = [&](const glm::mat4& m, float by) {
            return glm::length(glm::vec3(m * middle - middle)) + by * bone.Sphere.w;
        };
        furthest = std::max(furthest, std::max(off(pose[b], turned[b]), off(from, turned[parent])));
    }
    return furthest * scale;
}

}  // namespace se
