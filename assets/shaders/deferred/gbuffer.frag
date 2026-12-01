#version 430 core

layout(location = 0) out vec4 gPosition;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAlbedo;
layout(location = 3) out vec4 gEmissive;

in vec3 v_WorldPos;
in vec3 v_Normal;
in vec3 v_Color;

uniform vec3 uEmissiveColor;
uniform float uEmissiveFactor;
uniform vec3  uBaseColor;  // the surface's own colour (linear; white where a texture gives it)
uniform float uBaked;      // 1: its bounced light is baked (a lightmap): not taken again from the screen (bounce.frag)
uniform float uMirror;     // how much of a mirror it is (a smooth metal: 1): what it shows depends on where it is seen from

void main() {
    gPosition = vec4(v_WorldPos, 1.0);
    // w: 1, and over 1 by how much of a mirror the surface is (scene_light.glsl's reflections of
    // the screen do not take a mirror's colour on the screen for what it shows another way).
    gNormal = vec4(normalize(v_Normal), 1.0 + uMirror);
    // A surface that gives light of its own (a lamp's tube, a screen) counts as baked too: its
    // light is in the bake or comes from the lamp it stands for. Taken from the screen as well,
    // it would be counted twice, and a few rays finding so small and bright a thing leave specks.
    vec3  glow = uEmissiveColor * uEmissiveFactor;
    float lamp = step(0.25, max(glow.r, max(glow.g, glow.b)));
    gAlbedo = vec4(v_Color * uBaseColor, 1.0 - max(uBaked, lamp));
    gEmissive = vec4(glow, 1.0);
}
