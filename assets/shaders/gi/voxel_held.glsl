// The light the voxels hold for the surface at p that faces n: at it, or half a voxel in or out. False: none of them has it.
bool voxHeldAt(vec3 p, vec3 n, out vec3 light) {
    vec3 a    = abs(n);
    int  axis = a.x >= a.y && a.x >= a.z ? 0 : (a.y >= a.z ? 1 : 2), side = 2 * axis + (n[axis] > 0.0 ? 1 : 0), k = voxLevelAt(p);
    light = vec3(0.0);
    if (k < 0) return false;
    for (int i = 0; i < 3; ++i) {
        float off = i == 0 ? 0.0 : (i == 1 ? -0.5 : 0.5);
        ivec3 c   = ivec3(floor((p + n * (off * uVoxLevel[k].w) - uVoxLevel[k].xyz) / uVoxLevel[k].w));
        if ((voxSides(k, c) & (1u << uint(side))) == 0u) continue;
        light = voxSide(k, c, side);
        return true;
    }
    return false;
}
