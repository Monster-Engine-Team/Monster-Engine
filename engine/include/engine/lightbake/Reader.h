#pragma once
// What a texel of the finished map holds, and how it is read. The formulas are those of
// shaders/shape.glsl, compiled here as they are; the filtering is that of Taps.h.
#include <array>
#include <span>
#include <vector>

#include "engine/lightbake/MapFile.h"
#include "engine/lightbake/Taps.h"
#include "engine/lightbake/Tilts.h"

namespace se::bake {

// The numbers are those of BakedLean.
enum class Format {
    Flat   = 0,  // the light alone: a normal map changes nothing. 1 byte a texel
    Ahd    = 1,  // ambient and highlight: one direction and its share. 2 bytes
    LumaSh = 2,  // harmonics of the first order of the luminance. 2 bytes
    RgbSh  = 3,  // the same for red, green and blue apart. 4 bytes
};
enum class Turn { Linear = 0, Curved = 1 };  // how the harmonics are read; the other formats ignore it

constexpr const char* kFormatNames[] = {"flat", "ahd", "luma-sh", "rgb-sh"};
constexpr const char* kTurnNames[]   = {"linear", "curved"};
constexpr int         LeanMaps(Format f) {
    return f == Format::Flat ? 0 : f == Format::RgbSh ? 3 : 1;
}

// How the lean is chosen. Projected: that of the harmonics themselves. Fitted: the one that, read by
// `turn`, comes nearest to the light along the normals a normal map gives.
enum class Lean { Projected, Fitted };

// Light over pi along FrameOf(normal) * FitTilts()[i], traced. Without it the harmonics say what the
// light is along those normals, and of a small lamp they say it only roughly.
using Along = std::array<vec3, kFitTilts>;

// One texel: its light, and up to three of what the lean maps hold.
struct PackedTexel {
    vec3                light{0.0f};
    std::array<vec4, 3> lean{};
};

// The map as textures, still in floats: `light` for BC6H, `lean` for BC7 (0 to 1).
struct Packed {
    Format                                format = Format::Flat;
    int                                   width = 0, height = 0;
    std::vector<vec3>                     light;
    std::array<std::vector<vec4>, 3>      lean;
    std::vector<std::vector<PackedTexel>> vertices;  // of the meshes that keep their light there, as in Lightmap
};

PackedTexel PackTexel(const Arriving& arriving, const vec3& normal, Format format, Turn turn = Turn::Curved, Lean lean = Lean::Fitted, const Along* traced = nullptr);
// `drawn`: the meshes `file.unwrap` is of. Their normals are needed for light at vertices.
Packed Pack(const MapFile& file, Format format, Turn turn = Turn::Curved, Lean lean = Lean::Fitted, std::span<const Mesh> drawn = {});

// Light over pi along `n`; `own` is the surface's normal there. Along `own` it is the stored light.
vec3 ReadTexel(const PackedTexel& texel, Format format, const vec3& own, const vec3& n, Turn turn);
vec3 Read(const Packed& map, const vec2& uv, const vec3& own, const vec3& n, Turn turn, Filter filter);

// The lean of the arriving radiance for each colour: its first harmonics over its mean.
std::array<vec3, 3> LeanOf(const std::array<vec3, 9>& radiance);
vec3                LumaLeanOf(const std::array<vec3, 9>& radiance);

}  // namespace se::bake
