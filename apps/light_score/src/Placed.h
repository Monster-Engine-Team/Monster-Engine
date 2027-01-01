#pragma once
// A scene of meshes placed many times, as a renderer's exporter writes it: <file> says in lines what
// is in <file>.bin, every number there little-endian and 32 bits.
//
//   name <word>
//   camera <word> <from x y z> <at x y z> <degrees from bottom to top>
//   sun <to x y z> <radius in radians> <irradiance r g b>
//   sky <width> <height> <offset>                 r g b a floats, the first row straight down
//   texture <width> <height> <offset>             r g b a floats, linear, the first row v = 0
//   material <r g b> <texture or -1> <1: a hole where the texture's alpha is under a half>
//   mesh <vertices> <offset> <indices> <offset>   a vertex: position, normal, u v
//   place <mesh> <material> <copies> <offset>     a copy: the 16 floats of its matrix, column by column
#include <filesystem>
#include <map>
#include <string>

#include "engine/lightbake/Scene.h"

namespace light_score {

struct PlacedScene {
    se::bake::Scene                         scene;  // one mesh for each `place`, its copies written out
    std::map<std::string, se::bake::Camera> cameras;
};

// Throws std::runtime_error when the files cannot be read or a line is not understood.
PlacedScene ReadPlaced(const std::filesystem::path& path);

}  // namespace light_score
