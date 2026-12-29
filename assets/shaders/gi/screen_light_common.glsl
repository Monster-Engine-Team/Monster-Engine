// What the screen light's passes share, and what gi::SplitCascades asks of whoever uses it: uFrame, pcg, octDir, rayJitter, spLum, shBasis.
const float kPi = 3.14159265358979;
uniform uint uFrame;

// PCG, one step and its output (O'Neill 2014).
uint pcg(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

// The unit square to the sphere, every part of it to a part of the sphere as large (Clarberg 2008): the cells' light can be summed as it is.
vec3 octDir(vec2 at) {
    vec2  p   = at * 2.0 - 1.0, a = abs(p);
    float d   = 1.0 - a.x - a.y, r = 1.0 - abs(d);
    float phi = r > 1e-7 ? ((a.y - a.x) / r + 1.0) * (kPi / 4.0) : 0.0, f = r * sqrt(max(2.0 - r * r, 0.0));
    return vec3((p.x < 0.0 ? -1.0 : 1.0) * f * cos(phi), (p.y < 0.0 ? -1.0 : 1.0) * f * sin(phi), (d < 0.0 ? -1.0 : 1.0) * (1.0 - r * r));
}
vec2 octPlace(vec3 v) {
    vec3  a = abs(v);
    float r = sqrt(max(1.0 - a.z, 0.0)), y = r * (a.x + a.y > 1e-7 ? atan(a.y, a.x) * (2.0 / kPi) : 0.0);
    vec2  p = vec2(r - y, y);
    if (v.z < 0.0) p = 1.0 - p.yx;
    return vec2(v.x < 0.0 ? -p.x : p.x, v.y < 0.0 ? -p.y : p.y) * 0.5 + 0.5;
}

// The plane's low-discrepancy sequence by the plastic number (Roberts 2018), and the same for 1D by the golden ratio.
const vec2  kPlastic = vec2(0.7548776662, 0.5698402910);
const float kGolden  = 0.6180339887;
vec2 rayJitter(ivec2 probe) {
    uint h = pcg(uint(probe.x) + pcg(uint(probe.y)));
    return fract(vec2(float(h & 0xFFFFu), float(h >> 16u)) / 65536.0 + float(uFrame & 1023u) * kPlastic);
}

float spLum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }  // (ITU-R BT.709)

// The real spherical harmonics of the first three bands (Ramamoorthi and Hanrahan 2001).
void shBasis(vec3 d, out float y[9]) {
    y[0] = 0.282095;
    y[1] = 0.488603 * d.y, y[2] = 0.488603 * d.z, y[3] = 0.488603 * d.x;
    y[4] = 1.092548 * d.x * d.y, y[5] = 1.092548 * d.y * d.z, y[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    y[7] = 1.092548 * d.x * d.z, y[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}
