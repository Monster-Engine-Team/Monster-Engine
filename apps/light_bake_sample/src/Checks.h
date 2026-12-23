#pragma once
#include <string>

#include "engine/renderer/SceneRenderer.h"

namespace sample {

// The scene of TextureMaterial::Lightmap: a floor and a box with one, the box with a normal map too, under a
// sun, a sky and a lamp. Written to `path` where there is no such file; compared with it where there is.
// Returns the number of failures.
int CheckOldLightmap(se::SceneRenderer& renderer, const std::string& path);

// A wall whose baked light is made up here, so that what the screen must show can be worked out: the light
// itself, read as the map is meant to be, along its normal and along a normal map's, from the map and from
// the vertices, in every variant of the shader; and that nothing which stands still lights it a second time.
// Returns the number of failures.
int CheckBakedLight(se::SceneRenderer& renderer);

}  // namespace sample
