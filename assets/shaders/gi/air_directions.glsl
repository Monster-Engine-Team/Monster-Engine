// Directions spread evenly over the sphere: a spiral of golden sections (spherical Fibonacci points; Marques et al.
// 2013, "Spherical Fibonacci Point Sets for Illumination Integrals"), turned at random as a whole.
const float kPi     = 3.14159265;
const float kGolden = 0.61803399;

vec3 airSpiral(int i, int count) {
    float z = 1.0 - 2.0 * (float(i) + 0.5) / float(count), a = 2.0 * kPi * fract(float(i) * kGolden);
    return vec3(sqrt(max(1.0 - z * z, 0.0)) * vec2(cos(a), sin(a)), z);
}
// pcg3d (Jarzynski and Olano 2020, "Hash Functions for GPU Rendering").
uvec3 airHash(uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z, v.y += v.z * v.x, v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z, v.y += v.z * v.x, v.z += v.x * v.y;
    return v;
}
// The turn of a point's directions at its n-th visit: evenly over all turns from visit to visit (the R3 sequence, Roberts
// 2018: powers of 1 / 1.2207440846), from a start of the point's own; as a quaternion by Shoemake 1992.
vec4 airTurn(int record, int visit) {
    vec3 u = fract(vec3(airHash(uvec3(record, 7u, 19u)) >> 8u) / 16777216.0 + float(visit & 4095) * vec3(0.8191725134, 0.6710436067, 0.5497004779));
    vec2 r = sqrt(vec2(1.0 - u.x, u.x)), a = 2.0 * kPi * u.yz;
    return vec4(r.x * sin(a.x), r.x * cos(a.x), r.y * sin(a.y), r.y * cos(a.y));
}
vec3 airTurned(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }
