#ifndef SUN_REACH_GLSL
#define SUN_REACH_GLSL
// How far the sun gets past what stands still (SunReach.cpp): a picture from the sun of the first
// thing met, in metres from a plane above everything, each level above the first the furthest of
// the four texels under it. What lies wholly deeper than that is dark whatever else there is: a
// point of it reads no shadow map, a caster there is drawn into none.
#ifdef SE_FEW_TEXTURES
bool sunReachDark(vec4 ball) { return false; }
#else
layout(binding = 42) uniform sampler2D uSunReach;
uniform int  uSunReachOn;
uniform vec4 uSunReachAcross;  // xyz, w: a point's place across the picture, 0..1
uniform vec4 uSunReachUp;      // ... and up it
uniform vec4 uSunReachAlong;   // ... and how far along the sun's way it is (m)

// Whether a ball (w: its radius) is surely out of the sun.
bool sunReachDark(vec4 ball) {
    if (uSunReachOn != 1) return false;
    vec2  at = vec2(dot(uSunReachAcross.xyz, ball.xyz) + uSunReachAcross.w, dot(uSunReachUp.xyz, ball.xyz) + uSunReachUp.w);
    float r  = ball.w * length(uSunReachAcross.xyz);
    vec2  lo = at - r, hi = at + r;
    if (any(lessThan(lo, vec2(0.001))) || any(greaterThan(hi, vec2(0.999)))) return false;
    float size  = float(textureSize(uSunReach, 0).x);
    int   level = int(ceil(log2(max(2.0 * r * size, 1.0))));
    float side  = float(textureSize(uSunReach, level).x);
    ivec2 a = ivec2(lo * side), b = ivec2(hi * side);
    float furthest = 0.0;
    for (int y = a.y; y <= b.y; ++y)
        for (int x = a.x; x <= b.x; ++x) furthest = max(furthest, texelFetch(uSunReach, ivec2(x, y), level).r);
    return dot(uSunReachAlong.xyz, ball.xyz) + uSunReachAlong.w - ball.w > furthest + 0.05;
}
#endif

#endif
