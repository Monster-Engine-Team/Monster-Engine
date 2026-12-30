// Where in a voxel one of its sides is (in voxels of the level, from its lowest corner): on the side's
// plane, the middle of the voxel but for the other surfaces that cross it there. A wall that stands on
// it (the voxel in front has that wall too): before the wall. An edge where it ends: on this side of
// it. False: between two that leave it no room, as the floor under a wall thinner than a voxel.
// Where a block that holds more than one surface sends its rays from: always one of its voxels (one of
// a single surface if it can), so that its light is that of a place, which a voxel sees or does not.
bool voxAnchor(int k, ivec3 c, int side, out vec3 at, out vec3 n) {
    uint  m  = voxSides(k, c);
    vec4  on = voxPlane(k, c, side);
    ivec3 ahead = c;
    ahead[side / 2] += (side & 1) == 1 ? 1 : -1;
    uint  front = voxSides(k, ahead);
    vec3  q     = on.xyz * on.w;
    n = on.xyz;
    for (int turn = 0; turn < 3; ++turn) {
        bool clear = true;
        for (int o = 0; o < 6; ++o) {
            if ((m & (1u << uint(o))) == 0u || o / 2 == side / 2) continue;
            vec4  across = voxPlane(k, c, o);
            vec3  along  = across.xyz - n * dot(across.xyz, n);
            float size   = dot(along, along);
            if (size < 0.36) continue;  // (the same surface, aslant)
            float way = (front & (1u << uint(o))) != 0u ? 1.0 : -1.0;
            float off = way * (dot(q, across.xyz) - across.w) - 0.05;
            if (off >= -1e-4) continue;
            clear = false;
            q    -= along * (way * off / size);
        }
        at = vec3(c) + 0.5 + q;
        if (clear) return true;
    }
    return false;
}
ivec3 voxOfBlock(int k, ivec3 base, int side) {
    ivec3 found = ivec3(-1);
    for (int j = 0; j < 8; ++j) {
        ivec3 c = base + ivec3(j & 1, (j >> 1) & 1, j >> 2);
        uint  m = voxSides(k, c);
        if ((m & (1u << uint(side))) == 0u) continue;
        if ((m & (4096u << uint(side))) == 0u) return c;
        if (found.x < 0) found = c;
    }
    return found;
}
