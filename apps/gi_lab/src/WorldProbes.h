#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <glm.hpp>

namespace lab {

/** @brief Packs active world cells into a directional atlas and schedules bounded refreshes per colour. */
class WorldProbes {
   public:
    static constexpr int kCells = 4 * 8 * 8 * 8, kCapacity = 1024, kDirections = 128;
    static constexpr int kHeader = kCells + 4 * kCapacity, kFloats = kHeader + 3 * kDirections * kCapacity;
    std::array<float, kHeader> header{};
    glm::vec3 focus{};
    int count = 0, valid = 0, first = 0, batch = 0;
    int box = -1, light = -1, size = -1;

    int limit = kCapacity;
    double lastMs = 0.0;
    void Reset() {
        box = -1, count = valid = first = batch = 0;
        limit = kCapacity;
        lastMs = 0.0;
    }

    // Delayed timestamp samples give a soft target. The dispatch count remains a hard upper bound.
    void Observe(double ms, int probes, float target) {
        if (ms <= 0.0 || probes <= 0 || target <= 0.0f) return;
        lastMs = ms;
        const double ratio = std::clamp(static_cast<double>(target) / ms, 0.5, 2.0);
        limit = std::clamp(static_cast<int>(std::lround(probes * ratio)), 1, kCapacity);
    }

    template<class Room>
    bool Schedule(const Room& room, int budget, glm::vec3 centre) {
        const auto& scene = room.Where();
        const bool changed = box != scene.Box || light != scene.Light || size != scene.Size || focus != centre;
        if (changed) {
            box = scene.Box, light = scene.Light, size = scene.Size, focus = centre;
            Rebuild(room);
            first = valid = 0;
        } else if (count) first = (first + batch) % count;
        batch = std::clamp(budget, 0, count);
        valid = std::min(count, valid + batch);
        return changed;
    }

   private:
    // Grid keys stay in world coordinates as the four nested windows follow the focus.
    template<class Room>
    void Rebuild(const Room& room) {
        const auto& settings = room.Get();
        const float n = static_cast<float>(settings.N);
        const auto lit = room.Lit();
        const glm::vec3 emitter(lit.x + 0.5f * lit.z, n, lit.y + 0.5f * lit.z);
        std::array<std::pair<float, int>, kCells> order;
        std::array<glm::vec3, kCells> centres;
        int active = 0;
        for (int level = 0; level < 4; ++level) {
            const float step = n / static_cast<float>(32 >> level);
            const glm::vec3 origin = glm::floor(focus / step) - 4.0f;
            for (int i = 0; i < 512; ++i) {
                const glm::vec3 p = (origin + glm::vec3(i % 8, (i / 8) % 8, i / 64) + 0.5f) * step;
                const auto edge = glm::min(p, glm::vec3(n) - p);
                float gap = std::min({edge.x, edge.y, edge.z});
                if (gap <= 0.0f) continue;
                if (settings.Box) gap = std::min(gap, glm::distance(p, glm::clamp(p, room.BoxLo(), room.BoxHi())));
                for (int b = 0; b < settings.Balls; ++b) {
                    const auto ball = room.Ball(b);
                    gap = std::min(gap, glm::distance(p, glm::vec3(ball)) - ball.w);
                }
                if (gap <= 0.0f) continue;
                const float source = glm::distance(emitter, p);
                if (level < 3 && gap > 1.6f * step && source > 2.5f * step) continue;
                const int key = level * 512 + i;
                centres[key] = p;
                order[active++] = {std::min(glm::distance(focus, p), source) + 0.5f * gap + step, key};
            }
        }
        count = std::min(active, kCapacity);
        std::partial_sort(order.begin(), order.begin() + count, order.begin() + active);
        header.fill(0.0f);
        for (int i = 0; i < count; ++i) {
            const int key = order[i].second;
            header[key] = static_cast<float>(i + 1);
            for (int a = 0; a < 3; ++a) header[kCells + 4 * i + a] = centres[key][a];
        }
    }
};

// Each lab transports one independent spectral channel. Equal channels share their entire atlas.
inline const char* const kWorldMesh = R"(
uniform int uTriangles;

uniform vec4 uVertex[144];
uniform float uShift;

float meshDistance(vec3 p, vec3 d, float limit) {
    vec3 origin = p - vec3(uShift * float(uN), 0.0, 0.0);
    for (int i = 0; i < 3 * uTriangles; i += 3) {
        vec3 a = uVertex[i].xyz * float(uN);
        vec3 e = uVertex[i + 1].xyz * float(uN) - a, f = uVertex[i + 2].xyz * float(uN) - a;
        vec3 h = cross(d, f), q = cross(origin - a, e);
        float det = dot(e, h);
        if (abs(det) < 1e-8) continue;
        float u = dot(origin - a, h) / det, v = dot(d, q) / det, t = dot(f, q) / det;
        if (min(u, v) >= -1e-6 && u + v <= 1.000001 && t > 1e-5 && t < limit) limit = t;
    }
    return limit;
}

)";

inline const char* const kWorldRead = R"(
bool worldBlocked(vec3 a, vec3 b) {
    if (blocked(a, b)) return true;
    vec3 ray = b - a;
    float t = length(ray);
    return uTriangles > 0 && t > 1e-5 && meshDistance(a, ray / t, t) < t;
}
bool separated(int f, vec2 a, vec2 b) {
    vec3 bias = faceNormal(f) * 0.001;
    return worldBlocked(facePoint(f, a) + bias, facePoint(f, b) + bias);
}
uniform vec3 uFocus;
uniform int uValid, uFirst, uCount;
vec3 worldPoint(int i) {
    int a = 2048 + 4 * i;
    return vec3(cache[a], cache[a + 1], cache[a + 2]);
}
int worldRay(int i, int r) { return 6144 + 3 * (128 * i + r); }
float worldLight(vec3 p, vec3 target, int face) {
    for (int level = 0; level < 4; ++level) {
        float stepSize = float(uN) / float(32 >> level);
        vec3 g = p / stepSize - (floor(uFocus / stepSize) - 4.0) - 0.5;
        ivec3 base = ivec3(floor(g));
        if (any(lessThan(base, ivec3(-1))) || any(greaterThan(base, ivec3(7)))) continue;
        vec3 w = fract(g);
        float sum = 0.0, total = 0.0;
        for (int j = 0; j < 8; ++j) {
            ivec3 o = ivec3(j & 1, (j >> 1) & 1, j >> 2), q = base + o;
            if (any(lessThan(q, ivec3(0))) || any(greaterThan(q, ivec3(7)))) continue;
            int i = int(cache[level * 512 + q.x + 8 * q.y + 64 * q.z]) - 1;
            if (i < 0 || i >= uValid) continue;
            vec3 mid = worldPoint(i), ray = target - mid;
            if (dot(ray, ray) < 1e-8 || worldBlocked(p, mid)) continue;
            int r = sphereCell(1, normalize(ray)), a = worldRay(i, r);
            float t = cache[a + 1];
            if (t <= 0.0 || int(cache[a + 2]) != face) continue;
            vec3 hit = mid + sphereMid(1, r) * t;
            if (distance(hit, target) > 0.8 * stepSize + 0.25 * length(ray)) continue;
            if (worldBlocked(p, mix(hit, mid, 0.0001))) continue;
            vec3 weight = mix(1.0 - w, w, vec3(o));
            float k = weight.x * weight.y * weight.z;
            sum += k * cache[a], total += k;
        }
        if (total > 0.001) return sum / total;
    }
    return -1.0;
}
)";

inline const char* const kWorldTrace = R"(
void main() {
    int id = threadId(), i = (uFirst + id / 128) % uCount, r = id % 128;
    vec3 p = worldPoint(i), d = sphereMid(1, r);
    int f;
    vec2 at;
    float t = traceCube(p, d, f, at);
    int a = worldRay(i, r);
    bool meshHit = uTriangles > 0 && meshDistance(p, d, t) < t;
    cache[a] = meshHit ? 0.0 : uTriangles > 0 ? leaveAt(f, at) : leaveWide(f, at, d, t, 4.0 * PI / 128.0);
    cache[a + 2] = float(f);
    cache[a + 1] = inBox || meshHit ? -1.0 : t;
}
)";

}  // namespace lab
