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
uniform float     uExposure;
uniform sampler2D uAdapted;
uniform float     uAuto;
uniform vec3      uKeyRange;  // key, least and most exposure

#ifdef SE_PICKED
layout(std430, binding = 1) readonly buffer Picked { uint uPicked[]; };  // the pixels that have a shape (lens_flare_pick.comp)
#endif

out vec2 vUV;
out vec3 vColor;

#include "../include/flare_light.glsl"

void main() {
    int  quad  = gl_VertexID / 6, v = gl_VertexID % 6;
#ifdef SE_PICKED
    quad = int(uPicked[quad]);
#endif
    // (Triangle A: left top, right top, left bottom; B: right bottom, left bottom, right top.)
    vec2 local = vec2(float(v % 2), (v > 1 && v < 5) ? 1.0 : 0.0);
    int  w     = int(uSize.x + 0.5);
    vec2 tile  = vec2(float(quad % w), float(quad / w));
    vec2 uv    = tile / uSize;
    vec2 pos   = (uv * 2.0 - 1.0) * 0.5;
    vec3 c     = flareLight(uInput, uv);
#ifdef SE_PICKED
    float on   = 1.0;
#else
    float on   = dot(c, vec3(1.0)) * flareExposure(uAdapted, uExposure, uAuto, uKeyRange) < uThreshold ? 0.0 : 1.0;
#endif
    vColor     = c / max(1.0, uKernel * uKernel);
    vUV        = local;
    // (Below the threshold the quad has no size: nothing is drawn.)
    gl_Position = vec4(pos + 2.0 * (local - 0.5) / uSize * uKernel * on, 0.0, 1.0);
}
