#pragma once
// What each texel stands for: up to 64 points spread over the part of it that is on a surface.
//
// A texel's answer is the mean light over those points. Points that are inside something are left
// out, points right against a wall are moved off it, and points of a smooth low-poly shape are lifted
// to where the round shape would be. A texel with a wall across it is split into pieces, one a side.
#include "engine/lightbake/Layout.h"
#include "engine/lightbake/Bvh.h"

namespace se::bake {

struct PlacementAsk {
    int points = 64;
    // The cures, one switch each: a check turns one off to see its fault.
    bool dropBuried = true;
    bool clear      = true;
    bool rounded    = true;
    bool split      = true;
    // Points with nothing near them are not asked about one by one. Off, to check that it changes nothing.
    bool quick      = true;
    // Only the texels that have something standing on their surface, or on what they read: for who looks for walls.
    bool nearOnly   = false;
    size_t maxPoints = 0;  // optional budget over occupied texels
};

// A point of the scene's surface.
struct SurfacePoint {
    uint32_t mesh = 0, triangle = 0;
    float    u = 0.0f, v = 0.0f;  // weights of the second and third corners
};

struct Placement {
    // One range for each piece: a texel that a wall cuts is there twice, its pieces side by side.
    Texels             texels;
    std::vector<vec2>       uv;      // of each point, where it is in the map
    std::vector<Place>      anchor;  // of each piece, the point nearest to the middle of its points
    std::vector<glm::dvec3> raised;  // the same, off the surface: from where pieces look for each other
    std::vector<int>        chart;   // of each piece
    // How much of each piece is seen: how far one can go from it, a mean over the half sphere, with 1 m
    // the most that counts and backs of faces as 0. 0.04 behind a rail, 0.25 in a cupboard, 0.5 in a
    // closet of 60 cm, near 1 in the open.
    std::vector<float>      open;
    // The chart that reads each texel, -1 for none: every texel that needs a value.
    std::vector<int> owner;
    size_t           touched = 0, buried = 0, points = 0;  // texels on a surface; those with every point inside something; points kept
};

Placement PlaceTexels(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, Filter filter = Filter::Bicubic, const PlacementAsk& ask = {});

// A point as the light should be asked there: with the cures of `ask`. False when it is inside something.
bool PlaceAt(const Scene& scene, const Bvh& bvh, const SurfacePoint& point, const PlacementAsk& ask, Place& place);
// The point as it is, with no cure.
Place RawPlace(const Scene& scene, const SurfacePoint& point);

// The lengths that go with a place this far from the origin: `lift` is how far a point is kept off
// its own surface, `clear` how far off others.
struct Offsets {
    double lift, clear;
};
Offsets OffsetsAt(const glm::vec3& at);

// A tenth of a texel above a point, or half way to what is over it.
glm::dvec3 Raised(const Bvh& bvh, const Place& place, float texelsPerMetre);
// Whether something stands between two raised points.
bool Apart(const Bvh& bvh, const glm::dvec3& a, const glm::dvec3& b);

}  // namespace se::bake
