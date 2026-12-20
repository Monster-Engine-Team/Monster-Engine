#version 430 core
// How far a lamp that stands still sees each way: the first thing that stands still along each
// direction (LampReach.cpp), one layer a lamp, the directions folded into a square (octahedron).
in vec2 vTexCoord;
layout(location = 0) out vec2 oReach;  // x: along the texel's middle; y: the nearest of that and four more across the texel

#include "../include/traced_shadow.glsl"
#include "../include/lamp_reach.glsl"

uniform vec4 uLamp;  // xyz: where it is, w: its range (m)

float reachAlong(vec2 uv) {
    vec3  d = lampReachDirection(uv);
    // (From 5 cm off the lamp, where the rays that go to it end: its own fitting is not met.)
    float t = closestStatic(uLamp.xyz + d * 0.05, d, uLamp.w);
    return t >= uLamp.w ? 60000.0 : 0.05 + t;
}

void main() {
    const float q = 0.25 / float(LAMP_REACH_SIZE);
    oReach.x = reachAlong(vTexCoord);
    oReach.y = min(oReach.x, min(min(reachAlong(vTexCoord + vec2(-q, -q)), reachAlong(vTexCoord + vec2(q, -q))),
                                 min(reachAlong(vTexCoord + vec2(-q, q)), reachAlong(vTexCoord + vec2(q, q)))));
}
