#version 430 core

// The layout of the meshes that come here: the scene's submissions, which are drawn by
// model.vert (position 0, normal 1, texture coordinate 2). (This read a colour at 1 and the
// normal at 2, the layout of the instanced primitives, which have a shader of their own: every
// normal written to the G-buffer was a texture coordinate, and the ambient occlusion worked out
// from them was wrong everywhere.)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 10) in mat4 a_Instance;  // SceneRenderer::SubmitBatch's copy (model.vert)

out vec3 v_WorldPos;
out vec3 v_Normal;
out vec3 v_Color;
out vec2 v_TexCoord;
out vec2 v_Atlas2;        // an impostor: the next picture's place
flat out float v_Share2;  // ... and its share (model.vert)

uniform mat4 uModel;
uniform int   uInstanced;
uniform float uLodFade;
flat out float v_LodFade;
uniform mat4 uView;
uniform mat4 uProj;
uniform float uShadingTime;  // s

// The water's surface laid into the depth (SceneRenderer::WriteWaterDepth) as its swells moved it.
#define OW_VERTEX
#include "../include/ocean_waves.glsl"
#include "../include/impostor.glsl"
uniform int uShading;  // 5: an impostor's card (model.vert)
invariant gl_Position;  // (model.vert's: the scene pass shades what this laid into the depth)

void main() {
    mat4  model = uModel;
    float view  = 0.0;
    float share = 0.0;  // an impostor's next picture's share (model.vert)
    v_LodFade   = uLodFade;
    if (uInstanced == 1) {
        model       = a_Instance;
        v_LodFade   = model[0][3];
        view        = model[1][3];
        share       = model[2][3];
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
    v_Atlas2 = vec2(0.0);
    v_Share2 = 0.0;
    if (uShading == 5) {
        vec3 world, right, toEye;
        vec2 atlas;
        seImpostorCard(model, view, a_Position.xy, a_TexCoord, inverse(uView)[3].xyz, world, atlas, right, toEye);
        v_WorldPos  = world;
        v_Normal    = toEye;  // (the card's: its picture's normals are the scene pass's)
        v_Color     = vec3(1.0);
        v_TexCoord  = atlas;
        v_Atlas2    = seImpostorNext(view, a_TexCoord);
        v_Share2    = share;
        gl_Position = uProj * uView * vec4(world, 1.0);
        return;
    }
    vec4 worldPos = model * vec4(a_Position, 1.0);
    if (uShading == 3) {  // foliage in the wind, as model.vert moves it (the scene pass reuses this depth)
        float w  = a_TexCoord.x * a_TexCoord.x;
        float ph = dot(worldPos.xz, vec2(0.11, 0.07)) + fract(a_TexCoord.y) * 6.2831;
        float s  = 0.65 + 0.35 * sin(uShadingTime * 1.3 + ph) + 0.15 * sin(uShadingTime * 3.1 + ph * 2.3);
        worldPos.xz += vec2(0.85, 0.35) * (0.22 * w * s);
        worldPos.y  -= 0.05 * w * s;
    }
    if (uWaveCount > 0) {
        vec2 rest = clamp(worldPos.xz, uWaveBounds.xy, uWaveBounds.zw);
        worldPos  = vec4(owSwellPoint(rest, uShadingTime, owSwellShoal(rest), a_TexCoord.x), 1.0);
    }
    v_WorldPos = worldPos.xyz;

    mat3 normalMatrix = transpose(inverse(mat3(model)));
    v_Normal = normalize(normalMatrix * a_Normal);

    v_Color = vec3(1.0);
    v_TexCoord = a_TexCoord;

    gl_Position = uProj * uView * worldPos;
}