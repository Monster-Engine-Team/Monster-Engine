#version 430 core
// =============================================================================
// Lens flares, first step (as Unreal's LensFlareBlurVS): a quad of the aperture's shape for each
// pixel of the quarter-resolution picture as bright as the threshold, the pixel's light spread
// over it. Six vertices a pixel, drawn with no vertex buffer. The picture is laid at half its
// size in the middle of the target (the guard band), so that the shapes of pixels near its
// edges stay inside.
// =============================================================================
uniform sampler2D uInput;     // the picture, a quarter of the screen's size
uniform vec2      uSize;      // its pixels
uniform float     uKernel;    // the shape's width, pixels
uniform float     uThreshold; // red + green + blue a pixel needs to make a shape, as it will be shown
// The exposure the picture will get after this (BloomPass::SetFlareExposure): set, and with the
// auto exposure the adapted luminance brought to the key, within its range.
uniform float     uExposure;
uniform sampler2D uAdapted;
uniform float     uAuto;
uniform vec3      uKeyRange;  // key, least and most exposure

out vec2 vUV;
out vec3 vColor;

float DiscMask(vec2 p) {
    float x = clamp(1.0 - dot(p, p), 0.0, 1.0);
    return x * x;
}

void main() {
    int  quad  = gl_VertexID / 6, v = gl_VertexID % 6;
    // (Triangle A: left top, right top, left bottom; B: right bottom, left bottom, right top.)
    vec2 local = vec2(float(v % 2), (v > 1 && v < 5) ? 1.0 : 0.0);
    int  w     = int(uSize.x + 0.5);
    vec2 tile  = vec2(float(quad % w), float(quad / w));
    vec2 uv    = tile / uSize;
    vec2 pos   = (uv * 2.0 - 1.0) * 0.5;
    vec3 c     = textureLod(uInput, uv, 0.0).rgb * DiscMask(pos);
    float e    = uExposure;
    if (uAuto > 0.5) e *= clamp(uKeyRange.x / max(texelFetch(uAdapted, ivec2(0), 0).r, 1e-3), uKeyRange.y, uKeyRange.z);
    float on   = dot(c, vec3(1.0)) * e < uThreshold ? 0.0 : 1.0;
    vColor     = c / max(1.0, uKernel * uKernel);
    vUV        = local;
    // (Below the threshold the quad has no size: nothing is drawn.)
    gl_Position = vec4(pos + 2.0 * (local - 0.5) / uSize * uKernel * on, 0.0, 1.0);
}
