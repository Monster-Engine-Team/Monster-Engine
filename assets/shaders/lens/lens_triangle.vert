#version 430 core
// One triangle over the whole target, no vertex buffer.
out vec2 vTexCoord;

void main() {
    vTexCoord   = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(vTexCoord * 2.0 - 1.0, 0.0, 1.0);
}
