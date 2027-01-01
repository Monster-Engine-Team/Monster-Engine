#include "engine/lightbake/Scene.h"

#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <unordered_map>

namespace se::bake {

static constexpr float kPi = std::numbers::pi_v<float>;

vec4 Texture::At(vec2 uv, bool clampV) const {
    const float x = uv.x * static_cast<float>(width) - 0.5f, y = uv.y * static_cast<float>(height) - 0.5f;
    const float fx = std::floor(x), fy = std::floor(y);
    const int   x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const auto  texel = [&](int i, int j) -> const vec4& {
        i = ((i % width) + width) % width;
        j = clampV ? glm::clamp(j, 0, height - 1) : ((j % height) + height) % height;
        return texels[static_cast<size_t>(j) * width + i];
    };
    return glm::mix(glm::mix(texel(x0, y0), texel(x0 + 1, y0), x - fx), glm::mix(texel(x0, y0 + 1), texel(x0 + 1, y0 + 1), x - fx), y - fy);
}

int Scene::Add(Material m) {
    materials.push_back(std::move(m));
    return static_cast<int>(materials.size()) - 1;
}

int Scene::Add(Texture t) {
    textures.push_back(std::move(t));
    return static_cast<int>(textures.size()) - 1;
}

void JoinVertices(Mesh& mesh) {
    using Key = std::array<float, 8>;
    struct Hash {
        size_t operator()(const Key& key) const {
            uint64_t h = 1469598103934665603ULL;
            for (float f : key) h = (h ^ std::bit_cast<uint32_t>(f + 0.0f)) * 1099511628211ULL;  // (+ 0: -0 is the same place)
            return static_cast<size_t>(h ^ (h >> 32));
        }
    };
    std::unordered_map<Key, uint32_t, Hash> numbers;
    numbers.reserve(mesh.position.size());
    std::vector<uint32_t> to(mesh.position.size());
    uint32_t              kept = 0;
    for (size_t v = 0; v < to.size(); ++v) {
        const vec3 p = mesh.position[v], n = mesh.normal[v];
        const vec2 uv          = mesh.uv[v];
        const auto [at, fresh] = numbers.try_emplace(Key{p.x, p.y, p.z, n.x, n.y, n.z, uv.x, uv.y}, kept);
        to[v]                  = at->second;
        if (!fresh) continue;
        mesh.position[kept] = p, mesh.normal[kept] = n, mesh.uv[kept] = uv;
        ++kept;
    }
    mesh.position.resize(kept), mesh.normal.resize(kept), mesh.uv.resize(kept);
    for (uint32_t& i : mesh.index) i = to[i];
}

// Blender's mapping, with its axes (x, -z, y).
vec2 SkyUv(const vec3& d) {
    return {0.5f - std::atan2(-d.z, d.x) / (2.0f * kPi), std::atan2(d.y, std::hypot(d.x, d.z)) / kPi + 0.5f};
}

vec3 SkyDirection(const vec2& uv) {
    const float around = (0.5f - uv.x) * 2.0f * kPi, up = (uv.y - 0.5f) * kPi;
    return {std::cos(up) * std::cos(around), std::sin(up), -std::cos(up) * std::sin(around)};
}

vec3 Scene::SkyAt(const vec3& direction) const {
    return sky.width ? vec3(sky.At(SkyUv(direction), true)) : vec3(0.0f);
}

void Scene::SkyOf(vec3 (*radiance)(const vec3&), int width) {
    sky.width  = width;
    sky.height = width / 2;
    sky.texels.resize(static_cast<size_t>(sky.width) * sky.height);
    for (int y = 0; y < sky.height; ++y)
        for (int x = 0; x < sky.width; ++x)
            sky.texels[static_cast<size_t>(y) * sky.width + x] =
                vec4(radiance(SkyDirection({(x + 0.5f) / sky.width, (y + 0.5f) / sky.height})), 1.0f);
}

}  // namespace se::bake
