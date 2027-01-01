// voxel_record.glsl - a plant's voxel read from its six words. Before it: SE_VOXEL_WORD(i), word i of the cluster indices.
#ifndef SE_VOXEL_RECORD
#define SE_VOXEL_RECORD

// A voxel (LeafVoxels.h), as its six words say it (VoxelRecord.cpp packs them).
const uint kSeVoxelBox = 1u, kSeVoxelCube = 2u;  // (else its leaves, as one triangle)
struct SeVoxel {
    vec3  position, normal, tangent;
    float side;      // which side the bitangent is on
    vec2  uv;
    uint  kind, bones;
    vec3  own, mixed;  // what its leaves cover: xx yy zz, xy xz yz; a box: half its size
    float together;    // the share of one leaf
    float cell;
    uint  corner;      // of the corner asked for, among the voxel's own
};

// The voxel corner `corner` of a cluster is of: `first`, its first word; `bounds`, its sphere; `cell`, the side of its
// voxels. The first word says how many of its voxels are of one triangle; those come first, then the ones of six.
SeVoxel seVoxelIn(uint first, vec4 bounds, float cell, uint corner) {
    uint single = SE_VOXEL_WORD(first), triangle = corner / 3u;
    uint k = triangle < single ? triangle : single + (triangle - single) / 6u;
    uint w = first + 1u + 6u * k;
    uint w0 = SE_VOXEL_WORD(w), w1 = SE_VOXEL_WORD(w + 1u), w3 = SE_VOXEL_WORD(w + 3u), w4 = SE_VOXEL_WORD(w + 4u), w5 = SE_VOXEL_WORD(w + 5u);
    SeVoxel x;
    x.corner   = triangle < single ? corner % 3u : (corner - 3u * single) % 18u;
    x.kind     = w0 >> 30u;
    uvec3 place = uvec3(w0, w0 >> 10u, w0 >> 20u) & 1023u | (uvec3(w3 >> 23u, w3 >> 26u, w3 >> 29u) & 7u) << 10u;
    x.position  = bounds.xyz + bounds.w * (2.0 / 8191.0 * vec3(place) - 1.0);
    vec2  p     = 2.0 / 4095.0 * vec2(w1 & 4095u, w1 >> 12u & 4095u) - 1.0;
    vec3  n     = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    float under = max(-n.z, 0.0);
    n.xy       += vec2(n.x < 0.0 ? under : -under, n.y < 0.0 ? under : -under);
    x.normal    = normalize(n);
    vec3  from  = normalize(abs(x.normal.z) < 0.9 ? vec3(x.normal.y, -x.normal.x, 0.0) : vec3(0.0, x.normal.z, -x.normal.y));
    float turn  = 6.2831853 / 256.0 * float(w1 >> 24u);
    x.tangent   = cos(turn) * from + sin(turn) * cross(x.normal, from);
    x.uv        = unpackHalf2x16(SE_VOXEL_WORD(w + 2u));
    x.bones     = w3 & 0x3FFFFFu;
    x.side      = (w3 & 0x400000u) != 0u ? -1.0 : 1.0;
    x.cell      = cell;
    x.mixed     = vec3(0.0), x.together = 0.0;
    if (x.kind == kSeVoxelBox) {
        if ((w5 >> 31u) != 0u) {
            // Wood uses the nearest grid position with the stored low ten bits (VoxelRecord::Pack).
            float stepSize = max(uintBitsToFloat(floatBitsToUint(cell) & 0x7f800000u) / 1024.0, 1.0 / 16777216.0);
            vec3 low = vec3(uvec3(w4, w4 >> 10u, w4 >> 20u) & 1023u);
            x.position = stepSize * (low + 1024.0 * round((x.position / stepSize - low) / 1024.0));
            x.own = stepSize * (vec3(uvec3(w5, w5 >> 10u, w5 >> 20u) & 1023u) + 1.0);
            return x;
        }
        x.own = x.cell / 65535.0 * vec3(w4 & 0xFFFFu, w4 >> 16u, w5 & 0xFFFFu);
        return x;
    }
    float scale = exp2((float(w4 >> 24u) - 160.0) / 8.0);
    x.own       = scale * unpackUnorm4x8(w4).xyz;
    x.mixed     = scale * unpackSnorm4x8(w5).xyz;
    x.together  = float(w5 >> 24u) / 255.0;
    return x;
}

// The side of the square that covers what a voxel's leaves do, seen along v; LeafVoxels::Side does the same sum.
float seVoxelSide(SeVoxel x, vec3 v) {
    float all  = sqrt(max(dot(x.own, v * v) + 2.0 * dot(x.mixed, vec3(v.x * v.y, v.x * v.z, v.y * v.z)), 0.0));
    float full = 1.0 - (1.0 - min(x.together * all, 1.0)) * exp((x.together - 1.0) * all);
    return x.cell * sqrt(full * (1.0 + 0.14 * full));  // (0.14: kLaidOver in LeafVoxels.cpp)
}
// The corners of the triangle as large as a square of that side, round its middle.
const vec2 kSeVoxelLeaf[3] = vec2[3](vec2(0.0, 0.8773827), vec2(-0.7598357, -0.4386914), vec2(0.7598357, -0.4386914));

#endif
