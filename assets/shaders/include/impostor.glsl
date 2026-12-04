// An impostor's card (TextureMaterial::kShadingImpostor, Impostor.h), in a vertex shader: turned to
// the eye round the upright axis, and where on the atlas the picture `view` is.
//   uShadingParams[0]: the axis's x and z, the card's half width, its foot's y (the model's own);
//   uShadingParams[1]: its top's y, the atlas's columns and rows, the views.
// The card's vertices: x across (-1..1), y up (0..1), and the picture's coordinate.
// Seen from between two of the pictures, the next one round (view + 1, its share in a copy's
// transform's [2][3]) is blended in by the fragment shader, colour and cut-out alike: two
// pictures each over part of the pixels would leave holes where their outlines differ.
#ifndef SE_IMPOSTOR_GLSL
#define SE_IMPOSTOR_GLSL
uniform vec4 uShadingParams[6];

// Where on the atlas the picture after `view` is.
vec2 seImpostorNext(float view, vec2 uv) {
    vec4  P1   = uShadingParams[1];
    float next = mod(view + 1.0, P1.w);
    return (vec2(mod(next, P1.y), floor(next / P1.y + 1e-3)) + uv) / P1.yz;
}

void seImpostorCard(mat4 model, float view, vec2 corner, vec2 uv, vec3 eye, out vec3 world, out vec2 atlas, out vec3 right, out vec3 toEye) {
    vec4  P0   = uShadingParams[0], P1 = uShadingParams[1];
    float s    = length(model[1].xyz);
    vec3  foot = (model * vec4(P0.x, P0.w, P0.y, 1.0)).xyz;
    vec3  d    = vec3(eye.x - foot.x, 0.0, eye.z - foot.z);
    toEye      = length(d) > 1e-4 ? normalize(d) : vec3(0.0, 0.0, 1.0);
    right      = vec3(toEye.z, 0.0, -toEye.x);
    world      = foot + right * (corner.x * P0.z * s) + vec3(0.0, corner.y * (P1.x - P0.w) * s, 0.0);
    vec2 cell  = vec2(mod(view, P1.y), floor(view / P1.y + 1e-3));
    atlas      = (cell + uv) / P1.yz;
}
#endif
