// voxMarch from a surface: up to tNear metres a voxel stops the ray only where the ray meets one of the
// surfaces in it from the front (each side's own plane, as voxel_write.glsl keeps it). The surface
// the ray leaves is in its own voxels, and so is the wall it meets in a corner: a ray that skipped a
// voxel to leave the one went through the other. And a thing is as big as it is, not as its voxels: a
// cube of 0.4 m that glows, seen 0.5 m wide, gave 1.5 times its light, and the walls' bounces all of it
// (so all along the ray: for its first 12 voxels alone, finer voxels made the room lighter).
// Where a ray meets one side's plane in front of another side's the voxel holds an edge. At a thing's
// own edge the surface ends there (the next voxel that way has none of it): the ray goes by. In a
// corner of a room it goes on behind the other: the ray is stopped.
uniform sampler3D uVoxNormal;
uniform float uVoxClump;  // m from the ray's start: past it voxClump holds. 0: never
// Surfaces that face five ways or six in one voxel, none of them glowing: leaves, a branch, a small thing. Their mean
// planes say little of where a ray meets them, and cost the most: from afar such a voxel stops the ray as it is.
bool voxClump(int k, ivec3 c, float t) {
    if (uVoxClump <= 0.0 || t < uVoxClump) return false;
    uint m = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
    return bitCount(m & 63u) >= 5 && (m & 4032u) == 0u;
}
uint voxSides(int k, ivec3 c) {
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) return 0u;
    return texelFetch(uVoxMask, voxTexel(k, c), 0).r;
}
// One side's plane in its voxel (read where it is wanted: the six held in an array took the
// registers of every ray that marches near, the radiance cache's and the probes' traces among them).
vec4 voxPlaneAt(ivec3 texel, int side) {
    vec4 nd = texelFetch(uVoxNormal, texel + ivec3(side * uVoxRes, 0, 0), 0);
    return vec4(normalize(nd.xyz * 2.0 - 1.0), nd.a * 2.0 - 1.0);
}
vec4 voxPlane(int k, ivec3 c, int side) { return voxPlaneAt(voxTexel(k, c), side); }
// (voxBack: a surface was met from behind on the way, which only a ray from inside a wall does, or one
// through a thing with a single side. It goes on, as if nothing were there.)
bool voxBack = false;
ivec3 voxAxis(int a) { return ivec3(a == 0 ? 1 : 0, a == 1 ? 1 : 0, a == 2 ? 1 : 0); }
bool voxFront(int k, ivec3 c, vec3 o, vec3 d) {
    ivec3 texel = voxTexel(k, c);
    uint m = texelFetch(uVoxMask, texel, 0).r & 63u;
    vec3 p = (o - uVoxLevel[k].xyz) / uVoxLevel[k].w - vec3(c) - 0.5;
    // (The nearest of its surfaces: past an outer corner's near face the ray would come out through the
    // back of the other, and what it met counted as seen from inside the wall.)
    float front = 1.0e30, behind = 1.0e30;
    // (Only the sides it has, and what costs reads last: this test was two thirds of the rays' time in a forest.)
    for (uint left = m; left != 0u; left &= left - 1u) {
        int   side = findLSB(left), a = side >> 1;
        uint  has  = 1u << uint(side);
        vec4  plane = voxPlaneAt(texel, side);
        float down = -dot(plane.xyz, d), above = dot(p, plane.xyz) - plane.w;
        // The origin is already biased along its own normal. A second bias would
        // discard the perpendicular wall at a corner, especially at grazing angles.
        if (abs(down) < 1e-6 || above * sign(down) <= 1e-6) continue;
        bool  back = down < 0.0;
        float at   = above / down;
        if (at >= (back ? behind : front)) continue;
        vec3 q = p + d * at;
        // (a quarter of a voxel over: round a bend each voxel has its own mean plane, and they do not meet)
        if (any(greaterThan(abs(q), vec3(0.75)))) continue;
        // (... and only where the surface goes on into the voxel over there: at its own edge it ends. The hole
        // of a hatch was a quarter of a voxel narrower each way, and what passed by a corner met its back.)
        ivec3 up = voxAxis(a), over = ivec3(floor(q * 0.98 + 0.5)) * (1 - up);
        if (over != ivec3(0) && (voxSides(k, c + over) & has) == 0u && (voxSides(k, c + over + up) & has) == 0u && (voxSides(k, c + over - up) & has) == 0u)
            continue;
        bool there = true;
        for (uint rest = m & ~(3u << uint(2 * a)); rest != 0u && there; rest &= rest - 1u) {
            int  other  = findLSB(rest);
            vec4 across = voxPlaneAt(texel, other);
            if (dot(q, across.xyz) <= across.w + 0.02) continue;
            there = (voxSides(k, c + voxAxis(other >> 1) * ((other & 1) == 1 ? 1 : -1)) & has) != 0u;
        }
        if (!there) continue;
        if (back) behind = at;
        else front = at, voxMet = side;
    }
    if (behind < front) voxBack = true;
    return front < 1.0e30;
}
