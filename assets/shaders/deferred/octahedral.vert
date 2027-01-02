#version 430 core
// An octahedral impostor's card (TextureMaterial::kShadingOctahedral): turned to the eye, cut in strips as wide as what the
// pictures show from there. SE_SHADOW: turned to the sun, into its depth map.
layout(location = 0) in vec3 a_Position;   // the strip's side (0 left, 1 right), its edge (0 lower, 1 upper), its number
layout(location = 10) in mat4 a_Instance;  // SceneRenderer::SubmitBatch's copy

uniform mat4 uModel;
uniform int  uInstanced;
#ifdef SE_SHADOW
uniform mat4 uLightSpaceMatrix;
uniform vec3 uToLight;
#else
uniform mat4 uView;
uniform mat4 uProj;
#endif
#include "../include/octahedral.glsl"
uniform sampler2D uOctaStrips;  // a strip across, a cell of directions down: left, right, and the card's foot and top

out vec3      v_World;      // on the card
out vec3      v_At;         // the same in the model's space, from its center
flat out vec3 v_Eye;        // the eye, in that space
flat out vec3 v_EyeWorld;
flat out vec3 v_Shares;     // of the three pictures
flat out vec3 v_Cells;      // their numbers in the atlas
flat out vec3 v_Right[3];
flat out vec3 v_Up[3];
flat out float v_Share;     // of the pixels this copy draws (SceneRenderer::SubmitBatch); 0: all
flat out float v_Simple;    // of the pixels that blend the pictures where the others trace them
flat out mat3 v_Turn;       // the model's normals to the world's

const float kSunAway = 1000.0;  // the sun taken as an eye so many of the model's radii off: its rays part by 0.06 degrees
const float kOverlap = 0.002;   // of the picture's half width, between two strips: no pixel falls in between

// The three views round `d`, and how near each of them it is (they add up to 1).
void chooseViews(vec3 d) {
    float side = uOctaGrid.x;
    vec2  at   = (seOctaPlaceOf(d) * 0.5 + 0.5) * (side - 1.0);
    vec2  base = clamp(floor(at), vec2(0.0), vec2(side - 2.0));
    vec2  f    = clamp(at - base, 0.0, 1.0);
    vec2  cells[3] = vec2[3](base, base + (f.x > f.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0)), base + 1.0);
    v_Shares = pow(vec3(1.0 - max(f.x, f.y), abs(f.x - f.y), min(f.x, f.y)), vec3(uOctaFine.w));
    v_Shares /= v_Shares.x + v_Shares.y + v_Shares.z;
    if (uOctaHow.x < 1.5) {
        int nearest = v_Shares.x >= v_Shares.y && v_Shares.x >= v_Shares.z ? 0 : v_Shares.y >= v_Shares.z ? 1 : 2;
        cells[0]    = cells[nearest];
        v_Shares    = vec3(1.0, 0.0, 0.0);
    }
    for (int i = 0; i < 3; ++i) {
        v_Cells[i] = cells[i].x + cells[i].y * side;
        seOctaAxes(seOctaDirection(cells[i] / (side - 1.0) * 2.0 - 1.0), v_Right[i], v_Up[i]);
    }
}

// The corner, in half widths of a picture, and the card's axes: those of its cell of directions, so that the strips measured
// over the cell fit every direction in it.
vec2 cornerOf(vec3 d, out vec3 right, out vec3 up) {
    float cells = uOctaGrid.w;
    vec2  cell  = clamp(floor((seOctaPlaceOf(d) * 0.5 + 0.5) * cells), vec2(0.0), vec2(cells - 1.0));
    vec3  middleRight, middleUp;
    seOctaAxes(seOctaDirection((cell + 0.5) / cells * 2.0 - 1.0), middleRight, middleUp);
    right = normalize(cross(middleUp, d));
    up    = cross(d, right);
    vec4  strip = texelFetch(uOctaStrips, ivec2(int(a_Position.z), int(cell.x + cell.y * cells)), 0);
    float edge  = a_Position.z + a_Position.y;
    float y     = mix(strip.z, strip.w, edge / uOctaGrid.z) + (a_Position.y > 0.5 ? kOverlap : 0.0);
    return vec2(a_Position.x < 0.5 ? strip.x : strip.y, y);
}

const float kSimpleComesIn = 0.25;  // of uOctaFar: over how much farther the pixels change over

void main() {
    mat4 model = uModel;
    v_Share    = 0.0;
    if (uInstanced == 1) {
        model       = a_Instance;
        v_Share     = model[0][3];
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
    vec3  center = (model * vec4(uOctaPlace.xyz, 1.0)).xyz;
    float radius = uOctaHow.w;
#ifdef SE_SHADOW
    v_EyeWorld = center + normalize(uToLight) * (kSunAway * radius * length(model[1].xyz));
#else
    v_EyeWorld = inverse(uView)[3].xyz;
#endif
    v_Turn = transpose(inverse(mat3(model)));
    v_Eye  = transpose(v_Turn) * (v_EyeWorld - center);
    vec3 d = v_Eye;
    if (uOctaGrid.y < 0.5) d.y = max(d.y, 0.0);  // (no view from under the horizon: the one at it)
    d = normalize(d);
    chooseViews(d);
    v_Simple = uOctaFar > 0.0 ? clamp((length(v_Eye) / uOctaFar - 1.0) / kSimpleComesIn, 0.0, 1.0) : 0.0;

    vec3  right, up;
    vec2  corner = cornerOf(d, right, up) * uOctaPlace.w;
    float away   = length(v_Eye);
    // A ball's outline is wider than its middle from near by; then brought forward along the eye's rays to the ball's near
    // side, so that what the card shows is never in front of it (the fragment's depth_greater).
    corner *= away / sqrt(max(away * away - radius * radius, 0.05 * away * away));
    v_At    = mix(v_Eye, right * corner.x + up * corner.y, max((away - radius) / away, 0.05));
    v_World = center + mat3(model) * v_At;
#ifdef SE_SHADOW
    gl_Position = uLightSpaceMatrix * vec4(v_World, 1.0);
#else
    gl_Position = uProj * uView * vec4(v_World, 1.0);
#endif
}
