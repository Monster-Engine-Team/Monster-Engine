#version 430 core

// The local exposure's bilateral grid: the picture's log luminance gathered by place (a coarse
// grid over the screen) and by brightness (uBins steps of uRange stops round the adapted
// luminance). One texel per cell and step, laid out step by step along x. Each holds the sum of
// the log luminances that fell in it and their weight, so that a lookup can blend neighbours
// before dividing. Read from the auto exposure's 64 x 64 log luminance (natural log times a
// weight, and the weight), each texel weighed by a tent over the neighbouring cells and over the
// neighbouring steps.
out vec4 FragColor;

uniform sampler2D uLogLuminance;
uniform sampler2D uAdapted;
uniform int uCells;  // cells across and down
uniform int uBins;
uniform float uRange;  // stops covered, centred on the adapted luminance

void main() {
    ivec2 texel = ivec2(gl_FragCoord.xy);
    int   bin   = texel.x / uCells;
    ivec2 cell  = ivec2(texel.x - bin * uCells, texel.y);
    ivec2 size  = textureSize(uLogLuminance, 0);
    vec2  per   = vec2(size) / float(uCells);  // source texels per cell
    float centre = log2(max(texelFetch(uAdapted, ivec2(0), 0).r, 1e-6));
    ivec2 lo = max(ivec2(floor((vec2(cell) - 1.0) * per)), ivec2(0));
    ivec2 hi = min(ivec2(ceil((vec2(cell) + 2.0) * per)), size);
    float sum = 0.0, weight = 0.0;
    for (int y = lo.y; y < hi.y; ++y) {
        float wy = max(1.0 - abs((float(y) + 0.5) / per.y - (float(cell.y) + 0.5)), 0.0);
        for (int x = lo.x; x < hi.x; ++x) {
            float wx = max(1.0 - abs((float(x) + 0.5) / per.x - (float(cell.x) + 0.5)), 0.0);
            vec2  s  = texelFetch(uLogLuminance, ivec2(x, y), 0).rg;
            if (s.g < 1e-4) continue;
            float lum = s.r / s.g * 1.442695;  // natural log to stops
            float at  = clamp((lum - centre) / uRange + 0.5, 0.0, 1.0) * float(uBins - 1);
            float w   = wx * wy * max(1.0 - abs(at - float(bin)), 0.0);
            sum += w * lum;
            weight += w;
        }
    }
    FragColor = vec4(sum, weight, 0.0, 1.0);
}
