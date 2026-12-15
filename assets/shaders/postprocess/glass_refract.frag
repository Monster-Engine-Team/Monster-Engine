#version 430 core
// What is behind the glass, seen through it bent (Unreal's DistortApplyScreenPS): the picture as it
// was before any glass, read where the glass's offsets say (the sum of every pane over the pixel,
// SceneRenderer::RenderGlassPass). Where no glass is, nothing is written.
uniform sampler2D uBehind;   // the picture so far, before the glass
uniform sampler2D uDistort;  // xy: the offset in uv; w: how many panes cover the pixel
out vec4 FragColor;

void main() {
    vec4 d = texelFetch(uDistort, ivec2(gl_FragCoord.xy), 0);
    if (d.w <= 0.0 || dot(d.xy, d.xy) == 0.0) discard;
    vec2 uv   = gl_FragCoord.xy / vec2(textureSize(uBehind, 0));
    FragColor = vec4(textureLod(uBehind, clamp(uv + d.xy, vec2(0.0), vec2(1.0)), 0.0).rgb, 1.0);
}
