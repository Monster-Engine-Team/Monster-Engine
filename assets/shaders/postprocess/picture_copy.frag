#version 430 core
// The picture as it is.
out vec4 FragColor;
in vec2 vTexCoord;
uniform sampler2D uPicture;
void main() { FragColor = texture(uPicture, vTexCoord); }
