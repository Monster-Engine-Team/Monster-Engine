#pragma once
// A scene's lightmap on disk, before it is made small. Nothing is lost: every number of `Arriving` in
// 32-bit floats. What a program ships is a BakedScene (BakedScene.h).
#include <string>
#include <vector>

#include "engine/lightbake/Unwrap.h"
#include "engine/lightbake/Shadow.h"

namespace se::bake {

struct MapFile {
    std::string       room;    // the scene's name: its triangles are not in the file
    Unwrap            unwrap;
    Lightmap          map;
    std::vector<vec3> normal;  // of each texel, the one its light was traced along; 0 where nothing is
    ShadowMap         shadow;  // without lights, `map` holds all the light; with them, all but theirs. As large as `map`
    std::vector<Mesh> meshes;  // what is drawn in place of the room's own when not empty: the same surfaces, cut where the map needs it
};

// The file is a row of sections, each with a name of 4 letters and its size: a section that a
// program does not know is skipped, so one can be added.
bool WriteMap(const MapFile& file, const std::string& path);
bool ReadMap(const std::string& path, MapFile& file);  // false: missing, cut short, or sizes that do not match

}  // namespace se::bake
