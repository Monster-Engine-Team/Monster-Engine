// (Then the blue noise, assets/shaders/include/blue_noise.glsl, shared with the glass; then this.)
// Where in its texel each ray of a probe goes this frame: the probe's blue noise (Lumen's
// BlueNoiseVec2 of the tile), moved each frame by the R2 sequence (Roberts 2018), which covers the
// texel evenly over any run of frames. Moved by white noise probes side by side erred the same way,
// and with 8 directions in turn the error stood still: where a lamp is seen thin along a ceiling the
// wall had blotches three probes wide. Neighbours now err against one another, so the filter between
// probes takes it out, and what is left changes and goes into the history's mean.
vec2 rayJitter(ivec2 probe) {
    return fract(blueNoise(probe) + float(uFrame % 1024u) * vec2(0.7548776662, 0.5698402910));
}
vec3 rayDir(ivec2 probe, ivec2 texel) { return octDir((vec2(texel) + rayJitter(probe)) / 8.0); }
// A ray of the importance sampling: a texel of the 8 x 8 map (level 1) or of the 16 x 16 one under it
// (level 0), packed x | y << 8 | level << 16.
void rayInfo(uint info, out vec2 texel, out float mip) {
    texel = vec2(float(info & 0xFFu), float((info >> 8u) & 0xFFu));
    mip   = float(16u >> ((info >> 16u) & 0xFFu));
}
// Where this frame's probes stand in their tiles: the whole grid moved by one of 8 Hammersley
// points in turn (Lumen's GetScreenTileJitter).
ivec2 tileJitter(int tile) {
    uint i = uFrame % 8u;
    return ivec2(vec2(float(i) / 8.0, float(bitfieldReverse(i) >> 16u) / 65536.0) * float(tile));
}
// The i-th of the eight places in a probe's tile where a probe of its own may be wanted (Lumen's
// GetAdaptiveSampleCoord: Hammersley points, seeded by the tile and the frame).
ivec2 adaptiveSample(ivec2 probe, uint i, int tile) {
    uint h = pcg(uint(probe.x) + pcg(uint(probe.y) + pcg(uFrame)));
    vec2 e = vec2(fract(float(i) / 8.0 + float(h & 0xFFFFu) / 65536.0), float((bitfieldReverse(i) >> 16u) ^ (h >> 16u)) / 65536.0);
    return probe * tile + tileJitter(tile) + clamp(ivec2(e * float(tile)), ivec2(0), ivec2(tile - 1));
}
layout(std430, binding = 3) buffer StatsBuffer { uint uStats[20]; };
uniform int uStatsOn;
float spLum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
void shBasis(vec3 d, out float y[9]) {
    y[0] = 0.282095;
    y[1] = -0.488603 * d.y;
    y[2] = 0.488603 * d.z;
    y[3] = -0.488603 * d.x;
    y[4] = 1.092548 * d.x * d.y;
    y[5] = -1.092548 * d.y * d.z;
    y[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    y[7] = -1.092548 * d.x * d.z;
    y[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}
