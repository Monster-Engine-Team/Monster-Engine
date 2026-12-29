#pragma once
// A bake's scene as a .gltf file and a .bin beside it: its meshes, and its materials matt, without
// gloss and of one colour. Lamps, sun and sky stay out.
#include <filesystem>

#include "engine/lightbake/Scene.h"

namespace light_score {

// Throws std::runtime_error when a file cannot be written.
void WriteGltf(const se::bake::Scene& scene, const std::filesystem::path& path);

}  // namespace light_score
