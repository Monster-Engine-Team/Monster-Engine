#version 430 core
// PictureMeter's histogram: the red, green and blue counts laid over one another, the luminance as a line on them.
out vec4 FragColor;
in vec2 vTexCoord;

const int kBins = 256;
layout(std430, binding = 0) readonly buffer Bins { uint bins[4 * kBins]; };
layout(std430, binding = 1) readonly buffer Summary {
    uint  total, under, over;
    float adapted;
    uint  peak;
    float low, middle, high;
};
uniform vec2 uSize;  // of this drawing, in pixels

// (The square root: a small count is still seen beside a large one.)
float Height(int channel, int bin) { return sqrt(float(bins[channel * kBins + clamp(bin, 0, kBins - 1)]) / float(max(peak, 1u))); }

void main() {
    int   bin = int(vTexCoord.x * float(kBins));
    float y   = vTexCoord.y * 1.04;
    vec3  c   = vec3(0.05);
    for (int k = 0; k < 3; ++k)
        if (y < Height(k + 1, bin)) c[k] += 0.42;
    float line = Height(0, bin), next = Height(0, bin + 1), thick = 1.5 / uSize.y;
    if (y > min(line, next) - thick && y < max(line, next) + thick) c = vec3(0.92);
    FragColor = vec4(c, 1.0);
}
