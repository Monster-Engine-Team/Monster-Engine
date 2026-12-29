#include "engine/lightbake/Shadow.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <numeric>

namespace se::bake {

namespace shader {
using namespace glm;
#include "shaders/lamp.glsl"
}  // namespace shader

vec3 Unshadowed(const Scene& scene, int light, const vec3& at, const vec3& n) {
    if (light == kSunLight) return scene.sun.irradiance * shader::SunLight(n, glm::normalize(scene.sun.to), scene.sun.radius);
    const Lamp& lamp = scene.lamps[light];
    return lamp.radiance * shader::LampLight(at, n, lamp.at, lamp.radius);
}

std::string LightName(const Scene& scene, int light) {
    if (light == kSunLight) return "the sun";
    char        text[96];
    const vec3& at = scene.lamps[light].at;
    std::snprintf(text, sizeof text, "lamp %d at (%.2f, %.2f, %.2f)", light, at.x, at.y, at.z);
    return text;
}

std::vector<int> Colour(const std::vector<std::vector<uint8_t>>& joined, int colours, int steps) {
    const int        n = static_cast<int>(joined.size());
    std::vector<int> best(n, -1), kept;
    for (int node = 0; node < n; ++node) {
        kept.push_back(node);
        std::vector<int> colour(n, -1);
        int              left = steps;
        const auto       fill = [&](const auto& self) -> bool {
            // The one with the fewest colours left goes first (Brelaz).
            int next = -1, most = -1, links = -1;
            for (const int k : kept) {
                if (colour[k] >= 0) continue;
                unsigned taken = 0;
                int      open  = 0;
                for (const int o : kept)
                    if (joined[k][o]) {
                        if (colour[o] >= 0) taken |= 1u << colour[o];
                        else ++open;
                    }
                const int count = std::popcount(taken);
                if (count > most || (count == most && open > links)) next = k, most = count, links = open;
            }
            if (next < 0) return true;
            unsigned taken = 0;
            int      used  = 0;
            for (const int o : kept)
                if (colour[o] >= 0) {
                    used = std::max(used, colour[o] + 1);
                    if (joined[next][o]) taken |= 1u << colour[o];
                }
            for (int c = 0; c < std::min(colours, used + 1); ++c) {  // one unused colour is as good as another
                if (taken >> c & 1) continue;
                if (--left < 0) return false;
                colour[next] = c;
                if (self(self)) return true;
                colour[next] = -1;
            }
            return false;
        };
        if (fill(fill)) best = colour;
        else kept.pop_back();
    }
    return best;
}

ShadowMap MakeShadows(const Scene& scene, const ShadowInput& in, int channels) {
    const size_t texels = in.at.size();
    const int    lights = static_cast<int>(in.lights.size());
    ShadowMap    map;
    map.width = in.width, map.height = in.height;
    map.share.assign(texels, vec4(0.0f));
    map.lights.resize(lights);

    for (int i = 0; i < lights; ++i) {
        ShadowLight& l = map.lights[i];
        l.light = in.lights[i], l.low = vec3(1e30f), l.high = vec3(-1e30f);
        double power = 0.0;
        for (size_t t = 0; t < texels; ++t) {
            if (in.chart[t] < 0 || in.share[i][t] <= 0.0f) continue;
            power += Luminance(Unshadowed(scene, l.light, in.at[t], in.normal[t])) * in.share[i][t];
            // As far as a reading takes this texel's share.
            l.low = glm::min(l.low, in.at[t] - 2.0f * in.texel), l.high = glm::max(l.high, in.at[t] + 2.0f * in.texel);
        }
        l.power = static_cast<float>(power);
    }

    // Where a light is worked out, and where the map holds something of it.
    std::vector<std::vector<uint8_t>> uses(lights, std::vector<uint8_t>(texels, 0)), holds = uses;
    for (int i = 0; i < lights; ++i)
        for (size_t t = 0; t < texels; ++t) {
            if (in.chart[t] < 0) continue;
            const vec3& at     = in.at[t];
            const bool  inside = glm::all(glm::greaterThanEqual(at, map.lights[i].low)) && glm::all(glm::lessThanEqual(at, map.lights[i].high));
            uses[i][t]         = inside && Luminance(Unshadowed(scene, in.lights[i], at, in.normal[t])) > 0.0f;
            holds[i][t]        = in.share[i][t] > 0.0f;
        }
    // Two lights are joined when one is worked out where a reading, or a compressed block, takes from
    // a texel that holds the other: 3 texels away at most.
    std::vector<std::vector<uint8_t>> joined(lights, std::vector<uint8_t>(lights, 0));
    for (int y = 0; y < in.height; ++y)
        for (int x = 0; x < in.width; ++x) {
            const size_t t = static_cast<size_t>(y) * in.width + x;
            for (int a = 0; a < lights; ++a) {
                if (!holds[a][t]) continue;
                for (int j = std::max(y - 3, 0); j <= std::min(y + 3, in.height - 1); ++j)
                    for (int i = std::max(x - 3, 0); i <= std::min(x + 3, in.width - 1); ++i) {
                        const size_t o = static_cast<size_t>(j) * in.width + i;
                        if (in.chart[o] != in.chart[t]) continue;
                        for (int b = 0; b < lights; ++b)
                            if (b != a && uses[b][o]) joined[a][b] = joined[b][a] = 1;
                    }
            }
        }

    // The strongest first: they are the last to lose their channel.
    std::vector<int> order(lights);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return map.lights[a].power > map.lights[b].power; });
    std::vector<std::vector<uint8_t>> sorted(lights, std::vector<uint8_t>(lights, 0));
    for (int a = 0; a < lights; ++a)
        for (int b = 0; b < lights; ++b) sorted[a][b] = joined[order[a]][order[b]];
    const std::vector<int> colour = Colour(sorted, channels);
    for (int k = 0; k < lights; ++k) {
        ShadowLight& l = map.lights[order[k]];
        l.channel      = colour[k];
        for (size_t t = 0; l.channel >= 0 && t < texels; ++t)
            if (holds[order[k]][t]) map.share[t][l.channel] = std::max(map.share[t][l.channel], in.share[order[k]][t]);
    }
    return map;
}

vec3 ReadShadows(const Scene& scene, const ShadowMap& map, const vec2& uv, const vec3& at, const vec3& n, Filter filter) {
    const Taps taps = TapsAt(uv, map.width, map.height, filter);
    vec4       share(0.0f);
    for (int i = 0; i < taps.count; ++i) share += taps.weight[i] * map.share[static_cast<size_t>(taps.y[i]) * map.width + taps.x[i]];
    return ReadShadows(scene, map, share, at, n);
}

vec3 ReadShadows(const Scene& scene, const ShadowMap& map, const vec4& share, const vec3& at, const vec3& n) {
    vec3 light(0.0f);
    for (const ShadowLight& l : map.lights) {
        if (l.channel < 0 || glm::any(glm::lessThan(at, l.low)) || glm::any(glm::greaterThan(at, l.high))) continue;
        light += Unshadowed(scene, l.light, at, n) * share[l.channel];
    }
    return light;
}

}  // namespace se::bake
