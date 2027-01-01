#pragma once
#include <string>

#include "engine/renderer/SceneRenderer.h"

namespace sample {

// A wall whose baked light is made up here, so that what the screen must show can be worked out: the light
// itself, read as the map is meant to be, along its normal and along a normal map's, from the map and from
// the vertices, in every variant of the shader; and that nothing which stands still lights it a second time.
// Returns the number of failures.
int CheckBakedLight(se::SceneRenderer& renderer);

int BakeRooms(const std::string& directory, const std::string& group, const std::string& mode);
int ProbeRooms(se::SceneRenderer& renderer, const std::string& directory, const std::string& surfaces);

}  // namespace sample
