#pragma once
// What the two rooms add to the engine's probes in the world (gi::WorldCascades): where the rays start, what they meet,
// and what that sends back. Between kRoom and these come WorldCascades::Glsl() and kLight.

namespace room {

inline const char* const kWorldSends = R"(
vec3 outward(int face, vec3 p) { return face >= kFaces ? normalize(p - uBall[face - kFaces].xyz) : faceNormal(face); }
// The share of light that varnish or bare metal sends on, all ways together: f0 * x + y. Of what comes at the cosine c, and
// of what comes from everywhere alike. (Fits of the integral of GGX with Smith's shadows: 0.3 % off for a roughness.)
vec2 glossOf(float r, float c) {
    return vec2(((((1.5756 * r - 2.9216) * r + 0.8411) * r - 0.0733) * r + 0.9537) * (1.0 + (((-0.48 * r - 0.831) * r + 0.29) * r + 0.358) * (c - 0.6667)),
                max(((-0.0642 * r + 1.6204) * r - 2.65) * r + 1.1329, 0.0) * pow(clamp(1.0 - c, 0.0, 1.0), (4.645 * r - 7.033) * r + 5.328));
}
vec2 glossOf(float r) { return vec2((((1.5756 * r - 2.9216) * r + 0.8411) * r - 0.0733) * r + 0.9537, ((0.1011 * r - 0.1244) * r - 0.0235) * r + 0.05); }
// How bright the gloss is, to whom looks from `to`, of light that comes from `from`, against what it would be on white, matt.
// A light seen `wide` across (its half size over its distance) blurs it, and keeps its sum.
vec3 glossTo(vec3 n, vec3 to, vec3 from, float rough, vec3 f0, float wide) {
    float a = max(rough * rough, 1e-3), b = min(a + 0.5 * wide, 1.0), co = max(dot(n, to), 1e-2), ci = max(dot(n, from), 1e-2);
    vec3  m = normalize(to + from);
    return PI * fresnel(f0, dot(to, m)) * ggx(dot(n, m), b) * smith(co, a) * smith(ci, a) / (4.0 * co * ci);
}
// What a place sends to whom looks from `to` (0: to all alike, its gloss spread evenly).
vec3 leaving(int face, vec3 p, float level, vec3 to) {
    if (face == kEmitter) return vec3(0.0);  // (the lamp's own light is counted apart)
    vec3  n = outward(face, p), q = p + n * kOff, colour;
    float rough;
    bool  metal;
    surface(face, p, exp2(level) / float(uCount.x), colour, rough, metal);
    vec3 around = XBOUNCES == 1 ? vec3(0.0) : worldLight(p, n, uWorldSecond).rgb, from = lamp(q, n, 4) * uLightColour.rgb, beam = torchOn(q, n);
    if (rough == 0.0) return colour * (around + from + beam) + glowOf(face);
    bool seen = to != vec3(0.0);
    vec3 f0 = metal ? colour : vec3(0.04), matt = metal ? vec3(0.0) : colour * (1.0 - (seen ? fresnel(f0, dot(n, to)).r : 0.04 + 0.96 / 21.0)), at = vec3(uLight.x + 0.5 * uLight.z, 1.0, uLight.y + 0.5 * uLight.z) - q, lit;
    float far = length(at);
    vec2 all = glossOf(rough), one = glossOf(rough, dot(n, at / far));
    vec3 sum = (matt + f0 * all.x + all.y) * around + (matt + (seen ? glossTo(n, to, at / far, rough, f0, 0.5 * uLight.z / far) : f0 * one.x + one.y)) * from;
    if (beam != vec3(0.0)) torch(q, lit), one = glossOf(rough, dot(n, lit)), sum += (matt + (seen ? glossTo(n, to, lit, max(rough, 0.2), f0, 0.0) : f0 * one.x + one.y)) * beam;
    return sum + glowOf(face);
}
vec3 leaving(int face, vec3 p, float level) { return leaving(face, p, level, vec3(0.0)); }
)";

// Where the first set starts: the places in sight. (WorldCascades::Aim then says which way each ray goes.)
inline const char* const kWorldFrom = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) writeonly uniform image2D uFrom;
layout(rgba16f, binding = 1) writeonly uniform image2D uFacing;
layout(rg32ui, binding = 5) readonly uniform uimage2D uSeen;
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFrom)))) return;
    ivec2 pixel = min(worldPixel(ray), uPixels - 1);
    uvec2 seen = imageLoad(uSeen, pixel).xy;
    int   face = int(seen.x);
    vec3  p = uEye + lookAt(vec2(pixel) + 0.5) * uintBitsToFloat(seen.y);
    imageStore(uFrom, ray, vec4(p, face != kEmitter ? 1.0 : 0.0)), imageStore(uFacing, ray, vec4(face != kEmitter ? outward(face, p) : vec3(0.0, 1.0, 0.0), 0.0));
}
)";
inline const char* const kWorldFirst = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) readonly uniform image2D uFrom;
layout(rgba16f, binding = 1) readonly uniform image2D uFacing;
layout(rgba16f, binding = 2) writeonly uniform image2D uFound;
layout(rgba32f, binding = 3) writeonly uniform image2D uOnFrom;
layout(rgba16f, binding = 4) writeonly uniform image2D uOnFacing;
layout(rg32ui, binding = 5) readonly uniform uimage2D uWay;
layout(rgba32f, binding = 6) readonly uniform image2D uLanded;
layout(rgba16f, binding = 7) readonly uniform image2D uLandedFacing;
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFrom)))) return;
    vec4  start = imageLoad(uFrom, ray), way = worldAimed(imageLoad(uWay, ray).xy), found = vec4(0.0);
    int   hit = kEmitter;
    bool  any = start.w > 0.0 && way.w > 0.0;
    vec3  p = start.xyz, n = imageLoad(uFacing, ray).xyz, h = p;
    if (any) {
        vec3  d = way.xyz, o = p + n * kOff;
        float t = trace(o, d, hit);
        h = o + d * t;
        found = vec4(leaving(hit, h, log2(max(0.2 * t * float(uCount.x), 1.0)), -d), t);
    }
    imageStore(uFound, ray, worldHalf(found));
    if (!worldGoesOn(ray)) return;
    bool on = any && hit != kEmitter;
    vec4 from = vec4(h, on ? 1.0 : 0.0), facing = vec4(on ? outward(hit, h) : n, 0.0), last = imageLoad(uLanded, ray / 2);
    if (worldWanders(ray / 2) && last.w > 0.0) from = last, facing = imageLoad(uLandedFacing, ray / 2);
    imageStore(uOnFrom, ray / 2, from), imageStore(uOnFacing, ray / 2, facing);
}
)";

inline const char* const kWorldNext = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) readonly uniform image2D uFrom;
layout(rgba16f, binding = 1) readonly uniform image2D uFacing;
layout(rgba16f, binding = 2) writeonly uniform image2D uFound;
layout(rg32ui, binding = 5) readonly uniform uimage2D uWay;
layout(rgba32f, binding = 6) writeonly uniform image2D uLanded;
layout(rgba16f, binding = 7) writeonly uniform image2D uLandedFacing;
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFrom)))) return;
    vec4 p = imageLoad(uFrom, ray), found = vec4(0.0), landed = vec4(0.0), facing = vec4(0.0);
    vec4 way = worldAimed(imageLoad(uWay, ray).xy);
    if (p.w > 0.0 && way.w > 0.0) {
        vec3  n = imageLoad(uFacing, ray).xyz, d = way.xyz, o = p.xyz + n * kOff;
        int   hit;
        float t = trace(o, d, hit);
        vec3  h = o + d * t;
        found = vec4(leaving(hit, h, log2(max(0.2 * t * float(uCount.x), 1.0)), -d), t);
        if (hit != kEmitter) landed = vec4(h, 1.0), facing = vec4(outward(hit, h), 0.0);
    }
    imageStore(uFound, ray, worldHalf(found)), imageStore(uLanded, ray, landed), imageStore(uLandedFacing, ray, facing);
}
)";

}  // namespace room
