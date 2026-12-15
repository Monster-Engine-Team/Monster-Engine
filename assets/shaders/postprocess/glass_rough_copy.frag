#version 430 core
// Rough glass, first step (Unreal's CopySceneColorDepthTexturePS): the picture before the glass,
// each colour clipped at 10 as it will be shown (bright highlights flicker once spread), and how
// far from the eye each pixel is, metres, in alpha; the mip chain is made from this.
uniform sampler2D uBehind;     // the picture so far, before the glass
uniform sampler2D uDepth;      // this frame's depth
uniform vec4      uProj;       // the projection's [2][2], [3][2], [0][0], [1][1]
// The exposure the picture will get (as the lens flares': PostProcessPipeline).
uniform float     uExposure;
uniform sampler2D uAdapted;
uniform float     uAuto;
uniform vec3      uKeyRange;   // key, least and most exposure
out vec4 FragColor;

void main() {
    ivec2 p    = ivec2(gl_FragCoord.xy);
    vec2  size = vec2(textureSize(uBehind, 0));
    float e    = uExposure;
    if (uAuto > 0.5) e *= clamp(uKeyRange.x / max(texelFetch(uAdapted, ivec2(0), 0).r, 1e-3), uKeyRange.y, uKeyRange.z);
    vec3  c    = min(texelFetch(uBehind, p, 0).rgb, vec3(10.0 / max(e, 1e-6)));
    float z    = uProj.y / (texelFetch(uDepth, p, 0).r * 2.0 - 1.0 + uProj.x);
    vec2  ndc  = (vec2(p) + 0.5) / size * 2.0 - 1.0;
    float far  = z * length(vec3(ndc.x / uProj.z, ndc.y / uProj.w, 1.0));
    FragColor  = vec4(c, min(far, 65000.0));
}
