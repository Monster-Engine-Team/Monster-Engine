// The light a ray from a place in the air finds: a surface's in the voxels, else the sky's.
uniform samplerCube uAirSky;
uniform float       uAirSkyLod, uAirSkyScale;
uniform float       uAirReach;      // m a ray goes
uniform float       uAirNearReach;  // m of it that surfaces are met as they are, and not as their voxels

vec3 airAlong(vec3 from, vec3 way, float skyLod) {
    int   level;
    ivec3 cell;
    float t;
    if (voxMarchNear(from, way, uAirNearReach, 0.0, uAirReach, level, cell, t)) return voxRadiance(level, cell, way);
    return textureLod(uAirSky, way, skyLod).rgb * uAirSkyScale;
}
