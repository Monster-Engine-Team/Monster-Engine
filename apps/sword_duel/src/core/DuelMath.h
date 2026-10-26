#pragma once
/**
 * DuelMath - Small math toolkit shared by the procedural animation and gameplay code.
 *
 * Character space convention (used by every system in this app):
 *   +Y is up, +Z is the character's forward and -X is the character's right.
 * Always build character-space vectors with CharVec(right, up, forward) so data reads naturally.
 */

#include <glm.hpp>
#include <gtc/quaternion.hpp>
#include <gtx/norm.hpp>
#include <gtx/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace SwordDuel {

constexpr float kPi    = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline constexpr glm::vec3 kUp{0.0f, 1.0f, 0.0f};
inline constexpr glm::vec3 kFwd{0.0f, 0.0f, 1.0f};
inline constexpr glm::vec3 kRight{-1.0f, 0.0f, 0.0f};

inline glm::vec3 CharVec(float right, float up, float forward) {
    return kRight * right + kUp * up + kFwd * forward;
}

inline glm::vec3 CharDir(float right, float up, float forward) {
    return glm::normalize(CharVec(right, up, forward));
}

inline float Radians(float deg) { return deg * (kPi / 180.0f); }
inline float Degrees(float rad) { return rad * (180.0f / kPi); }

inline float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

inline float WrapAngle(float rad) {
    while (rad > kPi) rad -= kTwoPi;
    while (rad < -kPi) rad += kTwoPi;
    return rad;
}

// --- Character-space rotations (positive angles in degrees) -----------------

inline glm::quat TurnLeft(float deg) { return glm::angleAxis(Radians(deg), kUp); }
inline glm::quat TurnRight(float deg) { return glm::angleAxis(-Radians(deg), kUp); }
// Rotates the upper body towards +forward (positive) or backwards (negative).
inline glm::quat BendForward(float deg) { return glm::angleAxis(Radians(deg), glm::cross(kUp, kFwd)); }
// Tilts the upper body towards the character's right side.
inline glm::quat LeanRight(float deg) { return glm::angleAxis(Radians(deg), glm::cross(kUp, kRight)); }

// World <-> character helpers (characters only rotate around Y).
inline glm::quat YawRotation(float yaw) { return glm::angleAxis(yaw, kUp); }
inline glm::vec3 YawForward(float yaw) { return {std::sin(yaw), 0.0f, std::cos(yaw)}; }
inline float     YawFromDirection(const glm::vec3& d) { return std::atan2(d.x, d.z); }

inline glm::vec3 Flatten(const glm::vec3& v) { return {v.x, 0.0f, v.z}; }

inline glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
    float len2 = glm::length2(v);
    return len2 > 1e-10f ? v / std::sqrt(len2) : fallback;
}

// --- Easing ------------------------------------------------------------------

enum class Ease : uint8_t { Linear, In, Out, InOut, OutBack, InCubic, OutCubic };

inline float ApplyEase(Ease e, float t) {
    t = Clamp01(t);
    switch (e) {
        case Ease::Linear: return t;
        case Ease::In: return t * t;
        case Ease::Out: return 1.0f - (1.0f - t) * (1.0f - t);
        case Ease::InOut: return t * t * (3.0f - 2.0f * t);
        case Ease::InCubic: return t * t * t;
        case Ease::OutCubic: {
            float u = 1.0f - t;
            return 1.0f - u * u * u;
        }
        case Ease::OutBack: {
            const float c1 = 1.70158f, c3 = c1 + 1.0f;
            float u = t - 1.0f;
            return 1.0f + c3 * u * u * u + c1 * u * u;
        }
    }
    return t;
}

inline float SmoothStep(float a, float b, float x) {
    float t = Clamp01((x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}

// Frame-rate independent exponential smoothing factor.
inline float Damp(float sharpness, float dt) { return 1.0f - std::exp(-sharpness * dt); }

inline glm::vec3 CatmullRom(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3,
                            float t) {
    float t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

// --- Rotation frames ---------------------------------------------------------

// Orthonormal basis whose X axis is `primary` and whose XY plane contains `secondary`.
inline glm::mat3 MakeFrame(const glm::vec3& primary, const glm::vec3& secondary) {
    glm::vec3 x = glm::normalize(primary);
    glm::vec3 y = secondary - x * glm::dot(secondary, x);
    if (glm::length2(y) < 1e-8f) {
        y = std::abs(x.y) < 0.9f ? glm::cross(x, kUp) : glm::cross(x, kFwd);
    }
    y           = glm::normalize(y);
    glm::vec3 z = glm::cross(x, y);
    return glm::mat3(x, y, z);
}

// Rotation that carries the frame (fromPrimary, fromSecondary) onto (toPrimary, toSecondary).
inline glm::quat FrameDelta(const glm::vec3& fromPrimary, const glm::vec3& fromSecondary,
                            const glm::vec3& toPrimary, const glm::vec3& toSecondary) {
    glm::mat3 from = MakeFrame(fromPrimary, fromSecondary);
    glm::mat3 to   = MakeFrame(toPrimary, toSecondary);
    return glm::normalize(glm::quat_cast(to * glm::transpose(from)));
}

inline glm::quat FromTo(const glm::vec3& from, const glm::vec3& to) {
    return glm::rotation(glm::normalize(from), glm::normalize(to));
}

// Twist angle of `q` around `axis` (swing-twist decomposition).
inline float TwistAngle(const glm::quat& q, const glm::vec3& axis) {
    glm::vec3 r(q.x, q.y, q.z);
    glm::vec3 p = axis * glm::dot(r, axis);
    glm::quat twist(q.w, p.x, p.y, p.z);
    if (glm::length2(glm::vec4(twist.w, twist.x, twist.y, twist.z)) < 1e-10f) return 0.0f;
    twist = glm::normalize(twist);
    float angle = 2.0f * std::atan2(glm::dot(glm::vec3(twist.x, twist.y, twist.z), axis), twist.w);
    return WrapAngle(angle);
}

// --- Springs -----------------------------------------------------------------

// Second-order dynamics (frequency in Hz, damping ratio, initial response).
// Gives secondary motion with controllable overshoot; stable for any dt we use.
template <typename T>
struct SecondOrder {
    T     y{};
    T     yd{};
    float k1 = 0.0f, k2 = 0.0f, k3 = 0.0f;
    T     xp{};
    bool  initialized = false;

    void Configure(float frequency, float damping, float response) {
        k1 = damping / (kPi * frequency);
        k2 = 1.0f / ((kTwoPi * frequency) * (kTwoPi * frequency));
        k3 = response * damping / (kTwoPi * frequency);
    }

    void Reset(const T& value) {
        y = xp      = value;
        yd          = value - value;
        initialized = true;
    }

    const T& Update(const T& x, float dt) {
        if (!initialized) Reset(x);
        if (dt <= 0.0f) return y;
        T     xd    = (x - xp) / dt;
        float k2Stable = std::max(k2, std::max(dt * dt / 2.0f + dt * k1 / 2.0f, dt * k1));
        xp = x;
        y  = y + dt * yd;
        yd = yd + dt * (x + k3 * xd - y - k1 * yd) / k2Stable;
        return y;
    }

    void AddImpulse(const T& velocity) { yd = yd + velocity; }
};

// Critically damped spring towards a target (SmoothDamp style).
template <typename T>
struct CriticalSpring {
    T value{};
    T velocity{};

    void Reset(const T& v) {
        value    = v;
        velocity = v - v;
    }

    const T& Update(const T& target, float halfLife, float dt) {
        float omega = 4.0f * 0.69314718f / std::max(halfLife, 1e-4f) * 0.5f;
        float x     = omega * dt;
        float e     = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
        T     delta = value - target;
        T     temp  = (velocity + delta * omega) * dt;
        velocity    = (velocity - temp * omega) * e;
        value       = target + (delta + temp) * e;
        return value;
    }
};

// Cheap smooth pseudo noise in [-1, 1] (sum of incommensurate sines).
inline float WobbleNoise(float t, float seed) {
    return 0.5f * std::sin(t * 1.31f + seed) + 0.3f * std::sin(t * 2.73f + seed * 1.7f) +
           0.2f * std::sin(t * 5.17f + seed * 2.3f);
}

// Deterministic lightweight RNG for gameplay decisions and FX.
struct Rng {
    uint32_t state = 0x9E3779B9u;
    explicit Rng(uint32_t seed = 1337u) : state(seed ? seed : 1u) {}
    uint32_t Next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    float Float01() { return (Next() & 0xFFFFFF) / float(0x1000000); }
    float Range(float a, float b) { return a + (b - a) * Float01(); }
    bool  Chance(float p) { return Float01() < p; }
    glm::vec3 InSphere() {
        for (int i = 0; i < 16; ++i) {
            glm::vec3 v(Range(-1, 1), Range(-1, 1), Range(-1, 1));
            if (glm::length2(v) <= 1.0f) return v;
        }
        return {0, 0, 0};
    }
};

}  // namespace SwordDuel
