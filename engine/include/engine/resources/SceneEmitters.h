#pragma once
// What gives off light in an imported scene, as lamps: each glowing mesh cut into islands of
// triangles that touch (a lamp's glass, a bulb, a sign), islands closer than `merge` joined. Each
// one's light is what its surface gives off as drawn (the material's colour times its map, the map
// read as the renderer reads it), so a lamp made of an island lights the world as brightly as it
// looks:
//
//   closed (a bulb, a lantern's glass):  intensity = radiance x area / 4, all round
//   flat (a sign, a panel):              intensity = radiance x area, along `facing`
//
//   std::vector<se::SceneEmitter> lamps = se::FindEmitters(scene);
//   for (const auto& e : lamps) AddLamp(e.position, e.radiance * e.area * (e.Flat() ? 1.0f : 0.25f));
#include <vector>

#include <glm.hpp>

#include "engine/resources/SceneImport.h"

namespace se {

struct SceneEmitter {
    glm::vec3 position{0.0f};  // its triangles' centre, by area
    glm::vec3 facing{0.0f};    // the area-weighted mean of their normals: length 1 a flat panel, 0 a closed shell
    glm::vec3 radiance{0.0f};  // linear, as drawn (by area)
    float     area      = 0.0f;
    float     radius    = 0.0f;  // of a sphere round its triangles
    int       material  = -1;
    int       triangles = 0;
    bool      Flat() const { return glm::length(facing) > 0.5f; }
};

// `merge`: islands whose spheres come this close are one (a lantern's panes); in the scene's units.
// `darkest`: triangles that give off less than this (the dark parts of a glow map) are left out.
std::vector<SceneEmitter> FindEmitters(const ImportedScene& scene, float merge = 0.1f, float darkest = 0.02f);

}  // namespace se
