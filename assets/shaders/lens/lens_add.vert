#version 430 core
// One triangle over the picture, or none when no light was found.
out vec2 vTexCoord;
uniform sampler2D uLight;

void main() {
    vTexCoord   = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    bool bright = texelFetch(uLight, ivec2(0), 0).a > 0.0;
    gl_Position = bright ? vec4(vTexCoord * 2.0 - 1.0, 0.0, 1.0) : vec4(2.0, 2.0, 2.0, 1.0);
}
