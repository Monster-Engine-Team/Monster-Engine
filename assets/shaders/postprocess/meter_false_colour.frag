#version 430 core
// The picture as a map of its brightness: PictureMeter's bands, and grey between them.
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uPicture;
#include "../include/picture_meter.glsl"

const int kMostBands = 12;
uniform vec4 uBands[kMostBands];  // colour, and where along the scale it ends; below 0 red: left grey
uniform int  uBandCount;

void main() {
    vec3  c     = texture(uPicture, vTexCoord).rgb;
    float along = AlongScale(vec3(dot(c, kLuminance)), Exposure()).x;
    vec3  shown = vec3(along);
    for (int i = 0; i < uBandCount; ++i) {
        if (along > uBands[i].w) continue;
        if (uBands[i].r >= 0.0) shown = uBands[i].rgb;
        break;
    }
    FragColor = vec4(shown, 1.0);
}
