#version 430 core
// Rough glass: one mip from the one above (Unreal's DownsampleColorCS), a bilinear read at the
// middle of each two by two.
uniform sampler2D uSource;
out vec4 FragColor;

void main() {
    vec2 uv   = (floor(gl_FragCoord.xy) * 2.0 + 1.0) / vec2(textureSize(uSource, 0));
    FragColor = textureLod(uSource, uv, 0.0);
}
