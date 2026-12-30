uniform usampler3D uVoxLight;
vec3 voxSide(int k, ivec3 c, int side) {
    return voxUnpack(texelFetch(uVoxLight, voxSideTexel(k, c, side), 0).r);
}
// The light a voxel sends back along -d: its sides that face the ray, each by how squarely. The others
// are backs, and send nothing: of a coarse voxel with a whole wall in it they are the wall's far side,
// and a ray along the wall took the sun on it into a shut room.
vec3 voxRadiance(int k, ivec3 c, vec3 d) {
    if (k < 0) return voxMoverGlow();
    if (voxMet >= 0) return voxSide(k, c, voxMet);  // (the surface it met: in a corner not the wall's light for the floor's)
    uint  m   = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
    vec3  w   = d * d, sum = vec3(0.0);
    float ws  = 0.0;
    for (int a = 0; a < 3; ++a) {
        int side = 2 * a + (d[a] > 0.0 ? 0 : 1);
        if ((m & (1u << uint(side))) != 0u) { sum += w[a] * voxSide(k, c, side); ws += w[a]; }
    }
    return ws > 1e-9 ? sum / ws : vec3(0.0);
}
// The light about p on level k: of each side that faces the ray, the four voxels round p in the side's
// own plane by how near (bilinear: as Lumen reads its surface cache between texels), the sides by how
// squarely they face it. Only voxels that hold one surface there (bits 12..17) are read beside p's own:
// between two of them there is no wall, or it would be in one. False: p's own voxel has no such side,
// and the light is a finer level's to tell.
bool voxLightAt(int k, vec3 p, vec3 d, out vec3 light) {
    light      = vec3(0.0);
    vec3  g    = (p - uVoxLevel[k].xyz) / uVoxLevel[k].w;
    ivec3 own  = ivec3(floor(g)), b = ivec3(floor(g - 0.5));
    if (any(lessThan(own, ivec3(0))) || any(greaterThanEqual(own, ivec3(uVoxRes)))) return false;
    vec3  f    = g - 0.5 - vec3(b);
    uint  m    = texelFetch(uVoxMask, voxTexel(k, own), 0).r;
    float all1 = 0.0;
    for (int a = 0; a < 3; ++a) {
        int  side = 2 * a + (d[a] > 0.0 ? 0 : 1);
        uint has = 1u << uint(side), mixed = 4096u << uint(side);
        if ((m & has) == 0u) continue;
        if ((m & mixed) != 0u) return false;
        int   u = (a + 1) % 3, v = (a + 2) % 3;
        vec3  sum = vec3(0.0);
        float ws  = 0.0;
        for (int n = 0; n < 4; ++n) {
            ivec3 c = own;
            c[u] = b[u] + (n & 1), c[v] = b[v] + (n >> 1);
            if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) continue;
            if ((texelFetch(uVoxMask, voxTexel(k, c), 0).r & (has | mixed)) != has) continue;
            float w = ((n & 1) == 1 ? f[u] : 1.0 - f[u]) * ((n >> 1) == 1 ? f[v] : 1.0 - f[v]);
            sum += w * voxSide(k, c, side), ws += w;
        }
        light += d[a] * d[a] * sum / max(ws, 1e-6), all1 += d[a] * d[a];
    }
    if (all1 < 1e-9) return false;
    light /= all1;
    return true;
}
// The light a cone of this radius picks up where it meets the voxels (found in level k, cell c, at
// p just inside it): read from the levels whose voxels are as wide as the cone there (each coarser
// level holds the mean of the finer one where they overlap: a mip chain), blended by how far between
// two it falls; as Lumen reads its surface cache at the cone's footprint. Where those hold other
// surfaces too, the coarsest that does not. p: where the ray enters the voxel it meets.
// uVoxWidest: the coarsest level a cone met in a finer one reads: voxels of 4 and 8 m hold a whole house, and mix its light.
uniform int uVoxWidest;
vec3 voxRadianceCone(int k, ivec3 c, vec3 p, vec3 d, float radius) {
    if (k < 0) return voxMoverGlow();
    float lf = clamp(log2(max(radius, 1e-4) / voxSize(k)), 0.0, float(max(uVoxWidest - k, 0)));
    int   l0 = k + int(floor(lf));
    vec3  wide, near;
    bool  far = fract(lf) > 0.0 && voxLightAt(l0 + 1, p, d, wide);
    for (int l = l0; l >= k; --l) {
        if (!voxLightAt(l, p, d, near)) continue;
        return far && l == l0 ? mix(near, wide, fract(lf)) : near;
    }
    return voxRadiance(k, c, d);
}
