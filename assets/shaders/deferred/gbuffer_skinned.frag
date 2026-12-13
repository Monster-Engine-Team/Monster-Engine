#version 430 core

layout(location = 0) out vec4 gPosition;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAlbedo;
layout(location = 3) out vec4 gEmissive;
layout(location = 4) out vec4 gMoved;  // how far the surface went since the last frame (m, world space)

in vec3 v_WorldPos;
in vec3 v_Normal;
in vec2 v_TexCoord;
in vec3 v_Moved;

uniform sampler2D uAlbedoTex;
uniform sampler2D uEmissiveTex;
uniform bool uHasAlbedoTex;
uniform bool uHasEmissiveTex;
uniform vec3 uEmissiveColor;
uniform float uEmissiveFactor;
// How far the mesh went since the last frame (m). Kept as minus that in the normal's alpha (a mesh
// that stands still writes 1 or more there): the screen probes tell what moves by it.
uniform float uSpeed;

void main() {
    gMoved = vec4(v_Moved, 1.0);
    gPosition = vec4(v_WorldPos, 1.0);
    gNormal = vec4(normalize(v_Normal), -max(uSpeed, 0.0));
    
    if (uHasAlbedoTex) {
        gAlbedo = texture(uAlbedoTex, v_TexCoord);
    } else {
        gAlbedo = vec4(0.8, 0.8, 0.8, 1.0);
    }
    
    // Use emissive texture if available, otherwise use uniform color
    if (uHasEmissiveTex) {
        gEmissive = vec4(texture(uEmissiveTex, v_TexCoord).rgb * uEmissiveFactor, 1.0);
    } else {
        gEmissive = vec4(uEmissiveColor * uEmissiveFactor, 1.0);
    }
}
