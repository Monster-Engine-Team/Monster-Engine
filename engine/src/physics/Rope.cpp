#include "engine/physics/Rope.h"

#include <emmintrin.h>

#include <algorithm>
#include <cmath>

namespace se {

namespace {

glm::vec3 Apply(const glm::mat4& m, const glm::vec3& p) { return glm::vec3(m * glm::vec4(p, 1.0f)); }

bool Finite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

glm::vec3 ClosestOnSegment(const glm::vec3& a, const glm::vec3& b, const glm::vec3& p) {
    const glm::vec3 ab = b - a;
    const float     l2 = glm::dot(ab, ab);
    if (l2 < 1e-12f) return a;
    return a + ab * std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f);
}

// Four capsules, to ask at once whether a point lies in any of them, by ClosestOnSegment's own sums. (Most points lie in none.)
struct FourCapsules {
    __m128 a[3], ab[3], length2, reach2;

    FourCapsules(const RopeCapsule* capsules, size_t count, float thickness) {
        alignas(16) float from[3][4] = {}, along[3][4] = {}, l2[4] = {1.0f, 1.0f, 1.0f, 1.0f}, r2[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        for (size_t k = 0; k < count; ++k) {
            const glm::vec3 way = capsules[k].b - capsules[k].a;
            const float     sq = glm::dot(way, way), r = capsules[k].radius + thickness;
            const bool      ball = sq < 1e-12f;
            for (int i = 0; i < 3; ++i) from[i][k] = capsules[k].a[i], along[i][k] = ball ? 0.0f : way[i];
            l2[k] = ball ? 1.0f : sq, r2[k] = r * r;
        }
        for (int i = 0; i < 3; ++i) a[i] = _mm_load_ps(from[i]), ab[i] = _mm_load_ps(along[i]);
        length2 = _mm_load_ps(l2), reach2 = _mm_load_ps(r2);
    }

    bool Hold(const glm::vec3& p) const {
        const auto dot = [](const __m128* u, const __m128* v) { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(u[0], v[0]), _mm_mul_ps(u[1], v[1])), _mm_mul_ps(u[2], v[2])); };
        __m128     at[3], off[3];
        for (int i = 0; i < 3; ++i) at[i] = _mm_set1_ps(p[i]), off[i] = _mm_sub_ps(at[i], a[i]);
        const __m128 t = _mm_min_ps(_mm_max_ps(_mm_div_ps(dot(off, ab), length2), _mm_setzero_ps()), _mm_set1_ps(1.0f));
        for (int i = 0; i < 3; ++i) off[i] = _mm_sub_ps(at[i], _mm_add_ps(a[i], _mm_mul_ps(ab[i], t)));
        return _mm_movemask_ps(_mm_cmplt_ps(dot(off, off), reach2)) != 0;
    }
};

}  // namespace

void Rope::Init(const RopeSettings& settings, const std::vector<glm::vec3>& path) {
    s_   = settings;
    const int n = std::max(2, s_.points);
    s_.points   = n;
    p_.assign(static_cast<size_t>(n), glm::vec3(0.0f));
    if (path.size() >= 2) {
        // Even spacing along the path as it is drawn.
        std::vector<float> at(path.size(), 0.0f);
        for (size_t i = 1; i < path.size(); ++i) at[i] = at[i - 1] + glm::distance(path[i - 1], path[i]);
        const float total = at.back();
        size_t      k     = 1;
        for (int i = 0; i < n; ++i) {
            const float want = total * static_cast<float>(i) / static_cast<float>(n - 1);
            while (k + 1 < path.size() && at[k] < want) ++k;
            const float span = at[k] - at[k - 1];
            const float u    = span > 1e-9f ? std::clamp((want - at[k - 1]) / span, 0.0f, 1.0f) : 0.0f;
            p_[static_cast<size_t>(i)] = glm::mix(path[k - 1], path[k], u);
        }
    } else if (path.size() == 1) {
        for (int i = 0; i < n; ++i) p_[static_cast<size_t>(i)] = path[0];
    }
    seg_ = (s_.length > 0.0f ? s_.length : 1.0f) / static_cast<float>(n - 1);
    prev_     = p_;
    pinFrom_  = p_;
    pinTo_    = p_;
    tetherAt_ = p_;
    invMass_.assign(static_cast<size_t>(n), 1.0f);
    tetherR_.assign(static_cast<size_t>(n), -1.0f);
    maxStretch_ = deepest_ = fastest_ = 0.0f;
}

void Rope::Pin(int i, const glm::vec3& to) {
    if (i < 0 || i >= Count()) return;
    const size_t k = static_cast<size_t>(i);
    if (invMass_[k] != 0.0f) prev_[k] = p_[k];  // newly held: it starts still
    invMass_[k] = 0.0f;
    pinTo_[k]   = to;
}

void Rope::Unpin(int i) {
    if (i < 0 || i >= Count()) return;
    invMass_[static_cast<size_t>(i)] = 1.0f;
}

bool Rope::Pinned(int i) const { return i >= 0 && i < Count() && invMass_[static_cast<size_t>(i)] == 0.0f; }

void Rope::Tether(int i, const glm::vec3& at, float radius) {
    if (i < 0 || i >= Count()) return;
    tetherAt_[static_cast<size_t>(i)] = at;
    tetherR_[static_cast<size_t>(i)]  = std::max(0.0f, radius);
}

void Rope::ClearTethers() { std::fill(tetherR_.begin(), tetherR_.end(), -1.0f); }

void Rope::Hook(const glm::vec3& at, float radius) {
    if (Finite(at)) hooks_.push_back({at, std::max(0.0f, radius)});
}

void Rope::PullToHooks() {
    for (const HookAt& h : hooks_) {
        // The nearest piece, and where along it.
        size_t best = 0;
        float  bestU = 0.0f, bestD = 1e30f;
        for (size_t i = 0; i + 1 < p_.size(); ++i) {
            const glm::vec3 ab = p_[i + 1] - p_[i];
            const float     l2 = glm::dot(ab, ab);
            const float     u  = l2 > 1e-12f ? std::clamp(glm::dot(h.at - p_[i], ab) / l2, 0.0f, 1.0f) : 0.0f;
            const float     d  = glm::distance(h.at, p_[i] + ab * u);
            if (d < bestD) bestD = d, best = i, bestU = u;
        }
        if (bestD <= h.radius || bestD < 1e-9f) continue;
        // Its two ends moved so that point comes to the hook's reach, each by its share.
        const float     wa = invMass_[best] * (1.0f - bestU), wb = invMass_[best + 1] * bestU;
        const float     k  = wa * (1.0f - bestU) + wb * bestU;
        if (k <= 1e-9f) continue;
        const glm::vec3 on   = glm::mix(p_[best], p_[best + 1], bestU);
        const glm::vec3 corr = (h.at - on) * (1.0f - h.radius / bestD);
        p_[best] += corr * (wa / k);
        p_[best + 1] += corr * (wb / k);
    }
}

void Rope::Carry(const glm::mat4& delta, float follow) {
    const float f = std::clamp(follow, 0.0f, 1.0f);
    for (size_t i = 0; i < p_.size(); ++i) {
        const float w = invMass_[i] == 0.0f ? 1.0f : f;
        p_[i]         = glm::mix(p_[i], Apply(delta, p_[i]), w);
        prev_[i]      = glm::mix(prev_[i], Apply(delta, prev_[i]), w);
        if (invMass_[i] == 0.0f) pinTo_[i] = Apply(delta, pinTo_[i]);
    }
}

void Rope::Teleport(const glm::mat4& delta) {
    for (size_t i = 0; i < p_.size(); ++i) {
        p_[i]     = Apply(delta, p_[i]);
        prev_[i]  = Apply(delta, prev_[i]);
        pinTo_[i] = Apply(delta, pinTo_[i]);
    }
}

void Rope::SetLength(float length) {
    if (p_.size() >= 2 && length > 0.0f && std::isfinite(length)) seg_ = length / static_cast<float>(p_.size() - 1);
}

float Rope::Length() const {
    float l = 0.0f;
    for (size_t i = 1; i < p_.size(); ++i) l += glm::distance(p_[i - 1], p_[i]);
    return l;
}

void Rope::Collide(glm::vec3& p, glm::vec3& prev, const RopeCapsule& c, bool friction) {
    const glm::vec3 on   = ClosestOnSegment(c.a, c.b, p);
    glm::vec3       d    = p - on;
    const float     r    = c.radius + s_.thickness;
    const float     d2   = glm::dot(d, d);
    if (d2 >= r * r) return;
    const float     dist = std::sqrt(d2);
    // Straight out from the line through the middle (a point right on it goes up).
    const glm::vec3 n = dist > 1e-6f ? d / dist : glm::vec3(0.0f, 1.0f, 0.0f);
    p                 = on + n * r;
    if (!friction) return;
    // No speed into it, and the sliding along it slowed by the friction.
    const glm::vec3 move   = p - prev;
    const float     into   = glm::dot(move, n);
    const glm::vec3 slide  = move - n * into;
    if (into < 0.0f) prev += n * into;
    prev += slide * std::clamp(s_.friction, 0.0f, 1.0f);
}

void Rope::Reset() {
    // Laid again between its held points, hanging from them past the last (or the first) one.
    const int n = Count();
    int       first = -1, last = -1;
    for (int i = 0; i < n; ++i)
        if (invMass_[static_cast<size_t>(i)] == 0.0f && Finite(pinTo_[static_cast<size_t>(i)])) {
            if (first < 0) first = i;
            last = i;
        }
    const glm::vec3 down = glm::length(s_.gravity) > 1e-6f ? glm::normalize(s_.gravity) : glm::vec3(0.0f, -1.0f, 0.0f);
    auto            held = [&](int i) { return pinTo_[static_cast<size_t>(i)]; };
    for (int i = 0; i < n; ++i) {
        glm::vec3& p = p_[static_cast<size_t>(i)];
        if (first < 0) {
            const glm::vec3 at = tetherR_[static_cast<size_t>(i)] >= 0.0f && Finite(tetherAt_[static_cast<size_t>(i)]) ? tetherAt_[static_cast<size_t>(i)] : glm::vec3(0.0f);
            p = at + down * (seg_ * static_cast<float>(i));
        } else if (i <= first) {
            p = held(first) + down * (seg_ * static_cast<float>(first - i));
        } else if (i >= last) {
            p = held(last) + down * (seg_ * static_cast<float>(i - last));
        } else {
            int a = i, b = i;
            while (invMass_[static_cast<size_t>(a)] != 0.0f) --a;
            while (invMass_[static_cast<size_t>(b)] != 0.0f) ++b;
            p = glm::mix(held(a), held(b), static_cast<float>(i - a) / static_cast<float>(b - a));
        }
    }
    prev_ = p_;
    ++resets_;
}

void Rope::Step(float dt, const std::vector<RopeCapsule>& colliders) {
    if (!Ready() || !(dt > 0.0f)) return;
    dt                 = std::min(dt, 0.05f);  // a long hitch is taken as a short one
    const size_t n     = p_.size();
    // A held point is never taken more than half a piece in a substep: a held end that jumps is
    // followed in more of them (up to 32), so the pieces behind it keep up instead of stretching.
    float pinMove = 0.0f;
    for (size_t i = 0; i < n; ++i)
        if (invMass_[i] == 0.0f && Finite(pinTo_[i])) pinMove = std::max(pinMove, glm::distance(p_[i], pinTo_[i]));
    const int    need  = seg_ > 1e-6f ? static_cast<int>(std::ceil(pinMove / (0.5f * seg_))) : 1;
    const int    sub   = std::clamp(need, std::max(1, s_.substeps), std::max(32, s_.substeps));
    const int    iters = std::max(1, s_.iterations);
    const float  h     = dt / static_cast<float>(sub);
    const float  keep  = std::exp(-std::max(0.0f, s_.damping) * h);
    const float  vmax  = std::max(0.0f, s_.maxSpeed) * h;
    // Two pieces turned by maxFold from straight hold their far ends 2 cos(maxFold / 2) pieces apart.
    const float foldRad = glm::radians(std::clamp(s_.maxFold, 0.0f, 179.0f));
    const float minSpan = 2.0f * seg_ * std::cos(0.5f * foldRad);

    for (size_t i = 0; i < n; ++i) pinFrom_[i] = p_[i];
    std::vector<FourCapsules> fours;
    for (size_t c = 0; c < colliders.size(); c += 4) fours.emplace_back(&colliders[c], std::min<size_t>(4, colliders.size() - c), s_.thickness);

    for (int k = 0; k < sub; ++k) {
        const float a = static_cast<float>(k + 1) / static_cast<float>(sub);
        for (size_t i = 0; i < n; ++i) {
            if (invMass_[i] == 0.0f) {
                prev_[i] = p_[i];
                p_[i]    = glm::mix(pinFrom_[i], pinTo_[i], a);
                continue;
            }
            glm::vec3   v   = (p_[i] - prev_[i]) * keep;
            const float len = glm::length(v);
            if (len > vmax && len > 0.0f) v *= vmax / len;
            prev_[i] = p_[i];
            p_[i] += v + s_.gravity * (h * h);
        }
        for (int it = 0; it < iters; ++it) {
            for (size_t i = 0; i + 1 < n; ++i) {
                const float w = invMass_[i] + invMass_[i + 1];
                if (w <= 0.0f) continue;
                const glm::vec3 d   = p_[i + 1] - p_[i];
                const float     len = glm::length(d);
                if (len < 1e-9f) continue;
                const glm::vec3 c = d * ((len - seg_) / (len * w));
                p_[i] += c * invMass_[i];
                p_[i + 1] -= c * invMass_[i + 1];
            }
            for (size_t i = 0; i + 2 < n; ++i) {
                const float w = invMass_[i] + invMass_[i + 2];
                if (w <= 0.0f) continue;
                const glm::vec3 d   = p_[i + 2] - p_[i];
                const float     len = glm::length(d);
                if (len >= minSpan || len < 1e-9f) continue;
                const glm::vec3 c = d * ((len - minSpan) / (len * w));
                p_[i] += c * invMass_[i];
                p_[i + 2] -= c * invMass_[i + 2];
            }
            if (!hooks_.empty() && (it + 1 < iters || iters == 1)) PullToHooks();
            // (A leash gives way to the length on the last pass: a held end taken far off pulls
            // the rope off its leashes, it does not stretch the piece between them.)
            const bool leash = it + 1 < iters || iters == 1;
            for (size_t i = 0; i < n; ++i) {
                if (invMass_[i] == 0.0f) continue;
                if (leash && tetherR_[i] >= 0.0f) {
                    const glm::vec3 d   = p_[i] - tetherAt_[i];
                    const float     len = glm::length(d);
                    if (len > tetherR_[i] && len > 1e-9f) p_[i] = tetherAt_[i] + d * (tetherR_[i] / len);
                }
                for (size_t f = 0; f < fours.size(); ++f) {
                    if (!fours[f].Hold(p_[i])) continue;
                    for (size_t c = 4 * f; c < std::min(4 * f + 4, colliders.size()); ++c) Collide(p_[i], prev_[i], colliders[c], it + 1 == iters);
                }
                if (p_[i].y < s_.floorY + s_.thickness) {
                    p_[i].y = s_.floorY + s_.thickness;
                    if (it + 1 == iters) {
                        glm::vec3 move = p_[i] - prev_[i];
                        if (move.y < 0.0f) prev_[i].y = p_[i].y;
                        prev_[i].x += move.x * s_.friction, prev_[i].z += move.z * s_.friction;
                    }
                }
            }
        }
    }

    // A state gone bad is laid back along its held points.
    bool bad = false;
    for (size_t i = 0; i < n && !bad; ++i) bad = !Finite(p_[i]) || !Finite(prev_[i]);
    const float apart = std::max(10.0f * seg_, 0.5f);  // (not "far": a Windows macro)
    for (size_t i = 0; i + 1 < n && !bad; ++i) bad = glm::distance(p_[i], p_[i + 1]) > apart;
    if (bad) Reset();

    maxStretch_ = 0.0f, deepest_ = 0.0f, fastest_ = 0.0f;
    for (size_t i = 0; i + 1 < n; ++i) maxStretch_ = std::max(maxStretch_, glm::distance(p_[i], p_[i + 1]) / seg_ - 1.0f);
    for (size_t i = 0; i < n; ++i) {
        fastest_ = std::max(fastest_, glm::distance(p_[i], prev_[i]) / h);
        if (invMass_[i] == 0.0f) continue;
        for (const RopeCapsule& c : colliders) deepest_ = std::max(deepest_, c.radius - glm::distance(p_[i], ClosestOnSegment(c.a, c.b, p_[i])));
    }
}

}  // namespace se
