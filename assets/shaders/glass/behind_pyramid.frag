#version 430 core
// The picture behind the panes in ever smaller sizes, without what stands before them: each texel's colour and nearness
// (1 / metres, even across a slanted plane) weighted by how much of it is behind.
layout(location = 0) out vec4 Colour;    // premultiplied, the weight in alpha
layout(location = 1) out vec2 Nearness;  // premultiplied too, and the weight again: how far a place is takes one read

uniform sampler2D uPicture;    // step 0: the full picture; else the size before
uniform sampler2D uDepth;      // step 0: the scene's depth without the glass; else the nearness of the size before
uniform sampler2D uPaneTiles;
uniform int       uFirst;
in vec2 vTexCoord;
#include "glass_view.glsl"

void main() {
    Colour   = vec4(0.0);
    Nearness = vec2(0.0);
    if (uFirst == 0) {
        // Four samples between texels: weights 1 3 3 1 across, as steady as a tent under a move of the picture.
        vec2 texel = 1.0 / vec2(textureSize(uPicture, 0));
        for (int i = 0; i < 4; ++i) {
            vec2 uv = vTexCoord + (vec2(i & 1, i >> 1) * 2.0 - 1.0) * 0.75 * texel;
            Colour += 0.25 * textureLod(uPicture, uv, 0.0);
            Nearness += 0.25 * textureLod(uDepth, uv, 0.0).rg;
        }
        return;
    }
    float pane = textureLod(uPaneTiles, vTexCoord, 0.0).r;
    ivec2 p    = ivec2(gl_FragCoord.xy) * 2;
    // Nearly everywhere all four are behind: a gather and one filtered read then do for eight.
    vec2 between = vec2(p + 1) / vec2(textureSize(uDepth, 0));
    vec4 depths  = textureGather(uDepth, between);
    vec4 metres4 = vec4(metresAhead(depths.x), metresAhead(depths.y), metresAhead(depths.z), metresAhead(depths.w));
    if (pane > 1e5 || all(greaterThanEqual(metres4, vec4(pane)))) {
        Colour   = vec4(min(textureLod(uPicture, between, 0.0).rgb, vec3(6e4)), 1.0);
        Nearness = vec2(0.25 * dot(1.0 / metres4, vec4(1.0)), 1.0);
        return;
    }
    for (int i = 0; i < 4; ++i) {
        ivec2 q      = min(p + ivec2(i & 1, i >> 1), textureSize(uDepth, 0) - 1);
        float metres = metresAhead(texelFetch(uDepth, q, 0).r);
        if (pane < 1e5 && metres < pane) continue;
        Colour += 0.25 * vec4(min(texelFetch(uPicture, q, 0).rgb, vec3(6e4)), 1.0);
        Nearness += 0.25 * vec2(1.0 / metres, 1.0);
    }
}
