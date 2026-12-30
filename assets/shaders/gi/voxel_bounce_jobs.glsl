layout(rgba16f, binding = 0) uniform image3D uBounceOut;
layout(std430, binding = 5) buffer BounceJobs { uvec4 args; uvec4 count; uint jobs[]; };  // groups; sides (x)
uniform samplerCube uSky;
uniform int   uLevel, uMaxFrames, uHasSky, uPass, uShare, uMips, uFresh, uBuried, uDiag;
uniform uint  uTurn;
uniform ivec3 uFirst, uWasFirst;  // the level's lowest voxel in the world's count of them, now and before
uniform float uSkyLod, uSkyScale, uMaxRay, uMaxDistance, uScale;

uint seed;
float rnd() {
    seed = seed * 747796405u + 2891336453u;
    uint w = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
    return float((w >> 22u) ^ w) / 4294967296.0;
}
bool solid(ivec3 c) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uVoxRes))) && texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r != 0u;
}
