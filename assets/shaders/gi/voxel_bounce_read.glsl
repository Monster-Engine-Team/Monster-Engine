// That light where a voxel's side is (c: the voxel of level k, p: its centre): the four blocks round
// it in the side's own plane, each by how near. A block that holds more than one surface (alpha below
// nought) may have its light from past a wall: the voxels of other blocks leave it out, and those in
// it take, of the four, the ones whose place they see (voxOfBlock). None yet (the level has just come
// here): the next level's.
uniform sampler3D uBounce;
uniform int   uBounceOn;
uniform ivec4 uBounceFirst[4];
uniform float uBounceScale[4];
vec4 voxBlock(int q, ivec3 B, int side) {
    int   h   = uVoxRes / 2;
    ivec3 in1 = B - (uBounceFirst[q].xyz >> 1);
    if (any(lessThan(in1, ivec3(0))) || any(greaterThanEqual(in1, ivec3(h)))) return vec4(0.0);
    ivec3 at = ((B % h) + h) % h;
    return texelFetch(uBounce, ivec3(at.x + side * h, at.y, at.z + q * h), 0);
}
bool voxSees(int k, vec3 a, vec3 b) {  // (in voxels of the level)
    vec3  d = (b - a) * uVoxLevel[k].w;
    float l = length(d);
    int   lv;
    ivec3 hc;
    float th;
    voxBack = false;
    return l < 1e-3 || !(voxMarchNear(uVoxLevel[k].xyz + a * uVoxLevel[k].w, d / l, 1.0e6, 0.0, l, lv, hc, th) || voxBack);
}
vec3 voxBounce(int k, ivec3 c, vec3 p, int side) {
    if (uBounceOn == 0) return vec3(0.0);
    int axis = side / 2, u = (axis + 1) % 3, w = (axis + 2) % 3;
    for (int q = k; q < uVoxLevels; ++q) {
        vec3  g   = p / (2.0 * uVoxLevel[q].w);
        ivec3 own = ivec3(floor(g)), b = ivec3(floor(g - 0.5));
        vec3  f   = g - 0.5 - vec3(b), sum = vec3(0.0);
        vec4  v0  = voxBlock(q, own, side);
        bool  mixed = q == k && (voxSides(k, c) & (262144u << uint(side))) != 0u;
        if (v0.a < 0.0 && !mixed) continue;
        vec3  from, n;
        if (mixed && !voxAnchor(k, c, side, from, n)) return vec3(0.0);
        float all1 = 0.0;
        for (int i = 0; i < 4; ++i) {
            ivec3 B = own;
            B[u] = b[u] + (i & 1), B[w] = b[w] + (i >> 1);
            vec4 v = B == own ? v0 : voxBlock(q, B, side);
            if (v.a == 0.0 || (v.a < 0.0 && !mixed)) continue;
            float t = ((i & 1) == 1 ? f[u] : 1.0 - f[u]) * ((i >> 1) == 1 ? f[w] : 1.0 - f[w]);
            if (mixed) {
                ivec3 there = voxOfBlock(q, 2 * B - uBounceFirst[q].xyz, side);
                vec3  to, nTo;
                if (there.x < 0 || !voxAnchor(q, there, side, to, nTo)) continue;
                if (there != c && !voxSees(q, from + n * 0.1, to + nTo * 0.1)) continue;
                t = max(t, 0.01);
            }
            sum += t * v.rgb, all1 += t;
        }
        if (all1 > 1e-3) return sum / all1 * uBounceScale[q];
        if (mixed) return vec3(0.0);
    }
    return vec3(0.0);
}
