// The places of the air whose light is known (gi::AirLight): points fixed in the world, in nested grids round the eye,
// each grid's points twice as far apart as the last's. A point's record is at its place in the world modulo the grid's
// width, so that what stays in the grid as the eye moves stays where it is in the buffer.
struct AirProbe {
    vec4  light[3];  // red, green, blue: xyz the mean of light times where it comes from, w the mean (exposure of the start)
    vec4  second[3]; // of each, the mean of light times xx, yy (a third off each), xy, xz of where from
    vec4  secondYz;  // and yz: red, green, blue
    uvec4 state;     // which point it is, the frame it was last asked for, its shift (24 bits) and visits (8), the frame it was last traced
};
layout(std430, binding = 13) buffer AirProbes { AirProbe airProbes[]; };

uniform int   uAirGrids;      // how many grids
uniform int   uAirAcross;     // points along a grid's side
uniform float uAirSpacing;    // m between the finest grid's points
uniform vec3  uAirEye;
uniform int   uAirFrame;
uniform uint  uAirEpoch;      // 1 to 3 in the two highest bits: another one after each reset

float airSpacing(int grid) { return uAirSpacing * float(1 << grid); }
// (A quarter of a spacing off the whole metres: in the middle of a voxel, not on the faces walls lie on.)
vec3  airPlace(int grid, ivec3 point) { return (vec3(point) + 0.25) * airSpacing(grid); }
ivec3 airLowest(int grid) { return ivec3(floor(uAirEye / airSpacing(grid))) - uAirAcross / 2; }
int   airRecord(int grid, ivec3 point) {
    ivec3 at = ((point % uAirAcross) + uAirAcross) % uAirAcross;
    return ((grid * uAirAcross + at.z) * uAirAcross + at.y) * uAirAcross + at.x;
}
// (Never 0, which is an empty record's.)
uint airName(ivec3 point) { return (uint(point.x) & 1023u) | ((uint(point.y) & 1023u) << 10u) | ((uint(point.z) & 1023u) << 20u) | uAirEpoch; }

uint airPackShift(vec3 shift) { return packSnorm4x8(vec4(shift, 0.0)) & 0xFFFFFFu; }
// In spacings of its grid, at most one each way.
vec3 airUnpackShift(uint packed24) { return unpackSnorm4x8(packed24 & 0xFFFFFFu).xyz; }

// The grid for p: the finest whose points go round it, and how much of the next one's light to take (0..1), so
// that nothing steps where one grid ends. Counted from the eye itself, not from the grid's corner, which jumps.
int airGridOf(vec3 p, out float next) {
    vec3  off = abs(p - uAirEye);
    float far = max(off.x, max(off.y, off.z));
    for (int k = 0; k < uAirGrids; ++k) {
        float reach = (float(uAirAcross / 2) - 2.0) * airSpacing(k);
        if (far >= reach && k + 1 < uAirGrids) continue;
        next = k + 1 < uAirGrids ? smoothstep(0.8, 1.0, far / reach) : 0.0;
        return k;
    }
    next = 0.0;
    return uAirGrids - 1;
}
