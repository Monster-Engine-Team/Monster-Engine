#version 430 core
// PictureMeter's scopes, drawn from its counts. uScope: 0 the histogram, 1 the waveform, 2 the vectorscope.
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
layout(std430, binding = 2) readonly buffer Scopes {
    uint waveform[3 * kBins * kBins];
    uint vectors[kBins * kBins];
};
uniform int   uScope;
uniform vec2  uSize;  // of this drawing, in pixels
uniform vec2  uGrid;  // the waveform's lines: middle grey's place along the scale, and from one line to the next
uniform float uZoom;  // the vectorscope's

const vec3 kLuminance = vec3(0.2126, 0.7152, 0.0722);

// (The square root: a small count is still seen beside a large one.)
float Height(int channel, int bin) { return sqrt(float(bins[channel * kBins + clamp(bin, 0, kBins - 1)]) / float(max(peak, 1u))); }

vec3 Histogram() {
    int   bin = int(vTexCoord.x * float(kBins));
    float y   = vTexCoord.y * 1.04;
    vec3  c   = vec3(0.05);
    for (int k = 0; k < 3; ++k)
        if (y < Height(k + 1, bin)) c[k] += 0.42;
    float line = Height(0, bin), next = Height(0, bin + 1), thick = 1.5 / uSize.y;
    if (y > min(line, next) - thick && y < max(line, next) + thick) c = vec3(0.92);
    return c;
}

vec3 Waveform() {
    ivec2 at        = ivec2(vTexCoord * float(kBins));
    float perColumn = float(max(total, 1u)) / float(kBins);
    vec3  c         = vec3(0.05);
    float fromGrey  = (vTexCoord.y - uGrid.x) / uGrid.y;
    float off       = abs(fromGrey - round(fromGrey)) * uGrid.y * uSize.y;
    if (off < 0.6) c = vec3(abs(fromGrey) < 0.5 ? 0.34 : 0.14);
    for (int k = 0; k < 3; ++k) {
        // (A 25th of the column at one level is drawn at full.)
        float share = float(waveform[(k * kBins + at.x) * kBins + at.y]) / perColumn;
        c[k]        = max(c[k], min(sqrt(share * 25.0), 1.0));
    }
    return c;
}

vec2 Chroma(vec3 c) {
    float y = dot(c, kLuminance);
    return vec2((c.b - y) / 1.8556, (c.r - y) / 1.5748);
}

vec3 Vectorscope() {
    ivec2 at = min(ivec2(vTexCoord * float(kBins)), ivec2(kBins - 1));
    vec2  cc = (vTexCoord - 0.5) / uZoom;
    float px = 1.0 / uSize.x / uZoom;
    vec3  c  = vec3(0.05);
    if (min(abs(cc.x), abs(cc.y)) < 0.6 * px) c = vec3(0.16);
    // Skin of every shade lies near this line: the hue is the blood's (the I axis of NTSC, 123 degrees).
    const vec2 kSkin = vec2(-0.5446, 0.8387);
    if (dot(cc, kSkin) > 0.0 && abs(cc.x * kSkin.y - cc.y * kSkin.x) < 0.7 * px) c = vec3(0.42, 0.33, 0.27);
    // The boxes: the six colours of a 75 % bar chart.
    for (int i = 1; i < 7; ++i) {
        vec3 bar  = vec3(i & 1, (i >> 1) & 1, (i >> 2) & 1) * 0.75;
        vec2 from = abs(cc - Chroma(bar));
        float edge = max(from.x, from.y);
        if (abs(edge - 0.02) < 0.8 * px) c = bar + 0.1;
    }
    uint count = vectors[at.y * kBins + at.x];
    if (count == 0u) return c;
    // Each point in its own hue, at a brightness by how many pixels are there.
    vec3  hue    = vec3(1.5748 * cc.y, 0.0, 1.8556 * cc.x);
    hue.g        = -(kLuminance.r * hue.r + kLuminance.b * hue.b) / kLuminance.g;
    vec3  tinted = clamp(0.6 + hue * 1.6, 0.0, 1.0);
    return mix(c, tinted, clamp(0.25 + 0.75 * sqrt(float(count) / float(max(total, 1u)) * 3000.0), 0.0, 1.0));
}

void main() {
    vec3 c = uScope == 0 ? Histogram() : uScope == 1 ? Waveform() : Vectorscope();
    FragColor = vec4(c, 1.0);
}
