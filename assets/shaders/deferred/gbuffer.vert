#version 430 core

// The layout of the meshes that come here: the scene's submissions, which are drawn by
// model.vert (position 0, normal 1, texture coordinate 2). (This read a colour at 1 and the
// normal at 2, the layout of the instanced primitives, which have a shader of their own: every
// normal written to the G-buffer was a texture coordinate, and the ambient occlusion worked out
// from them was wrong everywhere.)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;

out vec3 v_WorldPos;
out vec3 v_Normal;
out vec3 v_Color;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProj;
uniform float uShadingTime;  // s

// The water's surface laid into the depth (SceneRenderer::WriteWaterDepth) as its swells moved it.
#define OW_VERTEX
#include "../include/ocean_waves.glsl"

void main() {
    vec4 worldPos = uModel * vec4(a_Position, 1.0);
    if (uWaveCount > 0) {
        vec2 rest = clamp(worldPos.xz, uWaveBounds.xy, uWaveBounds.zw);
        worldPos  = vec4(owSwellPoint(rest, uShadingTime, owSwellShoal(rest), a_TexCoord.x), 1.0);
    }
    v_WorldPos = worldPos.xyz;

    mat3 normalMatrix = transpose(inverse(mat3(uModel)));
    v_Normal = normalize(normalMatrix * a_Normal);

    v_Color = vec3(1.0);

    gl_Position = uProj * uView * worldPos;
}