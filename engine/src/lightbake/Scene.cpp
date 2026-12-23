#include "engine/lightbake/Scene.h"

#include <cmath>
#include <numbers>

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
