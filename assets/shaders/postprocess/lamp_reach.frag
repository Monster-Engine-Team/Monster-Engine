#version 430 core
// How far a lamp that stands still sees each way: the first thing that stands still along each
// direction (LampReach.cpp), one layer a lamp, the directions folded into a square (octahedron).
in vec2 vTexCoord;
layout(location = 0) out float oReach;

#include "../include/traced_shadow.glsl"
#include "../include/lamp_reach.glsl"

uniform vec4 uLamp;  // xyz: where it is, w: its range (m)

void main() {
    vec3  d = lampReachDirection(vTexCoord);
    // (From 5 cm off the lamp, where the rays that go to it end: its own fitting is not met.)
    float t = closestStatic(uLamp.xyz + d * 0.05, d, uLamp.w);
    oReach  = t >= uLamp.w ? 60000.0 : 0.05 + t;
}
