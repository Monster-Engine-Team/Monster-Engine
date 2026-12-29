#pragma once
// The place the light score is worked out on: a porch, a log, a ring of stones and seven trees,
// every surface matt and of one colour, under a sun and a sky that is the same all round.
#include <optional>
#include <string>

#include "engine/lightbake/Scene.h"

namespace light_score {

se::bake::Scene Bench();

// "sol": the open side; "sombra": inside the porch. The picture is `width` x `height`.
std::optional<se::bake::Camera> BenchCamera(const std::string& name, int width, int height);

void SetUniformSky(se::bake::Scene& scene, const glm::vec3& radiance);

}  // namespace light_score
