// The triangles into the voxels. One thread a triangle: each voxel of the level its triangle overlaps
// (the separating axis test of Akenine-Moller) gets the sides the triangle faces (each axis its
// normal leans along by more than 0.2), its colour and normal on those sides, and its glow (the
// brightest a voxel is given, on the sides it is given for: the mask's bits 6 to 11. On all of them, the
// ceiling round a lamp against it glowed as the lamp as far as the voxel went). voxWrite: p0 to p2 in the world, nv a normal on the triangle's outer
// side.
layout(r32ui, binding = 0) uniform uimage3D uMask;
layout(rgba8, binding = 1) uniform writeonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform writeonly image3D uNormal;
layout(r32ui, binding = 3) uniform uimage3D uGlow;
uniform int   uLevel;
uniform ivec3 uFrom, uTo;  // the voxels that are filled
uniform vec4  uBox;        // the level's lowest corner (m), its voxel's size (m)

bool apart(vec3 a, vec3 v0, vec3 v1, vec3 v2) {
    float p0 = dot(v0, a), p1 = dot(v1, a), p2 = dot(v2, a);
    float r  = 0.5 * (abs(a.x) + abs(a.y) + abs(a.z));
    return max(max(p0, p1), p2) < -r || min(min(p0, p1), p2) > r;
}
// The triangle (relative to a voxel's centre, in voxels) overlaps the voxel.
bool overlaps(vec3 v0, vec3 v1, vec3 v2) {
    vec3 e0 = v1 - v0, e1 = v2 - v1, e2 = v0 - v2;
    for (int i = 0; i < 3; ++i) {
        vec3 a = vec3(0.0);
        a[i]   = 1.0;
        if (apart(cross(a, e0), v0, v1, v2) || apart(cross(a, e1), v0, v1, v2) || apart(cross(a, e2), v0, v1, v2)) return false;
        if (apart(a, v0, v1, v2)) return false;
    }
    vec3 n = cross(e0, e1);
    return abs(dot(n, v0)) <= 0.5 * (abs(n.x) + abs(n.y) + abs(n.z));
}
void voxWrite(vec3 p0, vec3 p1, vec3 p2, vec3 nv, vec3 albedo, vec3 glow) {
    vec3  nf  = cross(p1 - p0, p2 - p0);
    float len = length(nf);
    if (len < 1e-12) return;
    nf /= len;
    if (dot(nf, nv) < 0.0) nf = -nf;
    uint sides = 0u;
    for (int a = 0; a < 3; ++a)
        if (nf[a] * nf[a] > 0.04) sides |= 1u << uint(2 * a + (nf[a] > 0.0 ? 1 : 0));
    // (A hair into the thing: a face just between two voxels is in the one that has the thing, with its other faces,
    // which way it looks or not. In the voxel before it nothing said where it ends: the side of a lit panel 4 cm thick
    // shone as wide as the voxel.)
    vec3  hair = uBox.xyz + nf * (1e-3 * uBox.w);
    vec3  g0 = (p0 - hair) / uBox.w, g1 = (p1 - hair) / uBox.w, g2 = (p2 - hair) / uBox.w;
    ivec3 lo = max(ivec3(floor(min(min(g0, g1), g2))), uFrom);
    // An edge exactly on the far boundary has zero area in the next voxel.
    // Keep a planar triangle in its own slice even on a grid plane.
    vec3 high = max(max(g0, g1), g2);
    ivec3 hi = min(max(ivec3(ceil(high)) - 1, ivec3(floor(min(min(g0, g1), g2)))), uTo - 1);
    if (any(greaterThan(lo, hi))) return;
    uint glowBits = dot(glow, glow) > 0.0 ? voxPack(glow) : 0u;
    uint other    = onShape(p0, p1, p2) ? 0u : 1u << 30u;
    for (int z = lo.z; z <= hi.z; ++z)
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                vec3 cc = vec3(x, y, z) + 0.5;
                if (!overlaps(g0 - cc, g1 - cc, g2 - cc)) continue;
                ivec3 at = voxTexel(uLevel, ivec3(x, y, z));
                // (alpha: how far the triangle's plane is from the voxel's centre along the normal, in
                // voxels, -1..1 as 0..1: where the surface is, for its light to be worked out there)
                vec4  nOut = vec4(nf * 0.5 + 0.5, clamp(dot(nf, g0 - cc) * 0.5 + 0.5, 0.0, 1.0));
                imageAtomicOr(uMask, at, (glowBits != 0u ? sides | (sides << 6u) : sides) | other);
                for (int side = 0; side < 6; ++side) {
                    if ((sides & (1u << uint(side))) == 0u) continue;
                    ivec3 as = at + ivec3(side * uVoxRes, 0, 0);
                    imageStore(uAlbedo, as, vec4(albedo, 1.0));
                    imageStore(uNormal, as, nOut);
                }
                if (glowBits != 0u) imageAtomicMax(uGlow, at, glowBits);
            }
}
