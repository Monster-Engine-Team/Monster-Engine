#version 430 core
// Lens flares, first step: the pixel's light times the aperture's shape (lens_flare_blur.vert).
in vec2 vUV;
in vec3 vColor;
out vec4 FragColor;
uniform sampler2D uBokeh;
void main() {
    FragColor = vec4(vColor * texture(uBokeh, vUV).rgb, 1.0);
}
