#version 430 core
// What a pane lets through of the sun's light (glass.glsl, as for what is seen through it), at the
// slant the sun meets it. Blended by multiplying: the panes one behind the other, each its share.
#include "../include/glass.glsl"

uniform float uGlass;
uniform vec3  uGlassTint;
uniform float uGlassDirt;
uniform vec3  uToLight;

in vec3 vWorld;
in vec3 vNormal;
out vec4 FragColor;

void main() {
    vec3 n    = normalize(vNormal);
    FragColor = vec4(glassLetThrough(dot(n, uToLight), uGlass, uGlassTint, glassDirtAt(vWorld, n, uGlassDirt)), 1.0);
}
