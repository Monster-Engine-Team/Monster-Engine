#version 430 core

// One level of the scattered bloom (BloomPass::SetScatter): the blur carried up from the coarser
// level through a 3 x 3 tent, plus this level's own picture at its weight.
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uTexture;  // the coarser level
uniform sampler2D uLevel;    // this level, downsampled
uniform float uFilterRadius;
uniform float uCarry;   // weight of the coarser level
uniform float uWeight;  // weight of this level

void main() {
    float x = uFilterRadius;
    float y = uFilterRadius;
    vec3 a = texture(uTexture, vTexCoord + vec2(-x, -y)).rgb;
    vec3 b = texture(uTexture, vTexCoord + vec2( 0, -y)).rgb;
    vec3 c = texture(uTexture, vTexCoord + vec2( x, -y)).rgb;
    vec3 d = texture(uTexture, vTexCoord + vec2(-x,  0)).rgb;
    vec3 e = texture(uTexture, vTexCoord).rgb;
    vec3 f = texture(uTexture, vTexCoord + vec2( x,  0)).rgb;
    vec3 g = texture(uTexture, vTexCoord + vec2(-x,  y)).rgb;
    vec3 h = texture(uTexture, vTexCoord + vec2( 0,  y)).rgb;
    vec3 i = texture(uTexture, vTexCoord + vec2( x,  y)).rgb;
    vec3 carried = (e * 4.0 + (b + d + f + h) * 2.0 + (a + c + g + i)) / 16.0;
    FragColor = vec4(carried * uCarry + texture(uLevel, vTexCoord).rgb * uWeight, 1.0);
}
