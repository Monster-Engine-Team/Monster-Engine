// What the shaders and the program agree on. Read by both: GLSL with scalar layout, C++ with glm.
#ifndef SE_BAKE_SHARED_H
#define SE_BAKE_SHARED_H

#ifdef __cplusplus
#include <cstdint>

#include <glm.hpp>
namespace se::bake::gpu {
using namespace glm;
using uint = uint32_t;
#define SE_BAKE_POINTER(type, name) uint64_t name
#define SE_BAKE_ARRAY(name, type)
#else
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#define SE_BAKE_POINTER(type, name) type name
#define SE_BAKE_ARRAY(name, type)                                               \
    layout(buffer_reference, scalar, buffer_reference_align = 4) buffer name { \
        type at[];                                                             \
    };
#endif

// Corners' numbers in `positions`, `normals` and `uvs`.
struct Triangle {
    uvec3 corner;
    uint  material, mesh;
};

struct Surface {
    vec3 albedo;
    vec3 glow;
    uint texel;          // its texture's first one in `texels`
    uint width, height;  // 0: no texture
    float through;       // the share of the rays that cross it
    uint  mirror, sheet;
};

struct Bulb {
    vec3  at;
    float radius;
    vec3  radiance;
    vec3  to;            // of its cone. cosines `outer` (under -1: no cone) and `inner`
    float outer, inner;
    float range, least;  // 0: none
    uint  pastGlow;      // 1: what glows does not stop it
};

// A glowing triangle. `below` is the share of all the glowing power before it in the list.
struct Glower {
    uint  triangle;
    float below;
};

// A texel of the known light far brighter than the rest: the ceiling round a lamp, the sun on a floor. Its
// square, from `corner`; `below` as Glower's, `odds` how likely a place on it is picked, by square metre.
struct Bright {
    vec3  corner, across, up;
    uint  texel;
    float below, odds;
};

struct Spot {
    vec3 at, normal, face;
};

struct Span {
    uint first, count;
};

// What one run of paths brought to one range.
struct Sum {
    vec3  light;
    vec3  radiance[9];
    float inside;
    uint  paths, rays;
    uint  broken;  // paths that met or brought something that is not a number
};

struct ShareSum {
    float lit, open;
};

struct Seen {
    Spot spot;
    uint hit;
    vec3 albedo, glow;  // seen in mirrors: times theirs. Where nothing is met `glow` is the sky
};

SE_BAKE_ARRAY(Triangles, Triangle)
SE_BAKE_ARRAY(Surfaces, Surface)
SE_BAKE_ARRAY(Bulbs, Bulb)
SE_BAKE_ARRAY(Glowers, Glower)
SE_BAKE_ARRAY(Brights, Bright)
SE_BAKE_ARRAY(Spots, Spot)
SE_BAKE_ARRAY(Spans, Span)
SE_BAKE_ARRAY(Sums, Sum)
SE_BAKE_ARRAY(ShareSums, ShareSum)
SE_BAKE_ARRAY(Seens, Seen)
SE_BAKE_ARRAY(Floats, float)
SE_BAKE_ARRAY(Uints, uint)
SE_BAKE_ARRAY(Vec2s, vec2)
SE_BAKE_ARRAY(Vec3s, vec3)
SE_BAKE_ARRAY(Vec4s, vec4)

// The scene. Written once.
struct World {
    uint64_t tree;
    SE_BAKE_POINTER(Vec3s, positions);
    SE_BAKE_POINTER(Vec3s, normals);
    SE_BAKE_POINTER(Vec2s, uvs);
    SE_BAKE_POINTER(Triangles, triangles);  // the solid ones, then those with holes
    SE_BAKE_POINTER(Surfaces, surfaces);
    SE_BAKE_POINTER(Vec4s, texels);
    SE_BAKE_POINTER(Bulbs, bulbs);
    SE_BAKE_POINTER(Glowers, glowers);
    SE_BAKE_POINTER(Vec4s, sky);
    SE_BAKE_POINTER(Floats, skyRows);     // height + 1: the share of the sky's power below each row
    SE_BAKE_POINTER(Floats, skyColumns);  // (width + 1) a row: the same along the row
    SE_BAKE_POINTER(Floats, skyDensity);  // of a direction's place on the map, 1 on average
    uint  firstHoled;
    uint  bulbCount, glowerCount;
    float glowerPower;  // luminance times area, of all of them
    uint  skyWidth, skyHeight;
    vec3  sunTo;
    float sunHeight;    // 1 - cos of its radius
    vec3  sunRadiance;  // 0: no sun
};

#ifndef __cplusplus
layout(buffer_reference, scalar, buffer_reference_align = 8) buffer WorldAt {
    World world;
};
#endif

// The light a map already has, for paths to end on. Its triangles are the scene's in smaller pieces, mesh
// after mesh, in a tree of their own. `corners`: three for each, a place in the map and -1, or the light
// there itself; -2: none. `meshes`: which of the scene's meshes each is a piece of.
struct Known {
    uint64_t tree;
    SE_BAKE_POINTER(Uints, meshes);
    SE_BAKE_POINTER(Vec3s, corners);
    SE_BAKE_POINTER(Vec4s, texels);  // the fourth number 0: nothing to read there; over 1: 2 + its number in `brights`
    SE_BAKE_POINTER(Brights, brights);
    SE_BAKE_POINTER(Vec4s, glowing);  // KnownLight's, in the order of the World's triangles. 0: none
    uint  brightCount;
    uint  width, height;
    float nearest;  // metres: what is met closer than this is followed on
    SE_BAKE_POINTER(Uints, receivers);  // indexed by original mesh, null if all meshes receive light
};
#ifndef __cplusplus
layout(buffer_reference, scalar, buffer_reference_align = 8) buffer KnownAt {
    Known known;
};
#endif

// One dispatch of trace.comp: `slots` runs, each going on with its own sequence of paths.
struct TraceStep {
    SE_BAKE_POINTER(WorldAt, scene);
    SE_BAKE_POINTER(Spots, spots);
    SE_BAKE_POINTER(Spans, spans);
    SE_BAKE_POINTER(Uints, working);  // the ranges not finished yet
    SE_BAKE_POINTER(Sums, sums);      // `batches` for each range
    SE_BAKE_POINTER(KnownAt, known);
    uint firstSlot, slots, batches;
    uint firstPath, paths;
    uint seed, firstRange;  // the number of the list's first range in the caller's list
    uint take, plain;  // `take`: what may come straight to the place, the kTake below together
    uint bounces;  // the most a path takes
    uint recall;   // paths end where `known` has the light
    uint apart;    // over 0: the batches of a range are one run, each this many paths after the one before it
};

struct ShareStep {
    SE_BAKE_POINTER(WorldAt, scene);
    SE_BAKE_POINTER(Spots, spots);
    SE_BAKE_POINTER(Spans, spans);
    SE_BAKE_POINTER(ShareSums, sums);
    uint firstSlot, slots, batches;
    uint firstPath, paths;
    uint seed, firstRange;
    int  light;  // a lamp's number, -1 the sun
};

struct NearStep {
    SE_BAKE_POINTER(WorldAt, scene);
    SE_BAKE_POINTER(Spots, spots);
    SE_BAKE_POINTER(Vec3s, nears);
    uint firstSlot, slots, rays;
    uint seed, firstPlace;
};

struct LookStep {
    SE_BAKE_POINTER(WorldAt, scene);
    SE_BAKE_POINTER(Seens, seen);
    vec3 from, forward, right, up;  // `right` and `up` reach the picture's edges
    uint firstSlot, slots;
    uint width, height;
    uint around;  // every way round `from`, laid out as the sky's map is; mirrors followed
};

// sight.comp: how far points in the air see.
struct SightStep {
    SE_BAKE_POINTER(WorldAt, scene);
    SE_BAKE_POINTER(Vec3s, points);
    SE_BAKE_POINTER(Vec4s, sights);  // tile * tile a point: distance, its square, share of backs, share that leaves things
    uint  firstSlot, slots, tile;
    float farthest;
    uint  things;  // whether to count the things the rays leave
};

const uint kTakeLamps = 1u, kTakeSky = 2u, kTakeSurfaces = 4u;  // (the sun goes with the lamps)

#ifdef __cplusplus
}  // namespace se::bake::gpu
#endif
#undef SE_BAKE_POINTER
#undef SE_BAKE_ARRAY
#endif
