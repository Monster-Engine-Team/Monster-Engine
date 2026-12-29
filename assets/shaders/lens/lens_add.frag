#version 430 core
in vec2 vTexCoord;
out vec4 Out;
uniform sampler2D uGhosts;

void main() { Out = vec4(textureLod(uGhosts, vTexCoord, 0.0).rgb, 0.0); }
