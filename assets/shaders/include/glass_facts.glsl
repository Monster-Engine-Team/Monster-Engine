// What RoughGlass needs to know of the panes, drawn by model.frag into an RGBA32F target cleared to 0:
//   uGlassPass 5: the nearest face of the nearest pane. x: its shaded normal, y: its mesh's normal, z: roughness squared, plus 2
//                 for a solid piece, w: metres in front of the eye along its axis.
//   uGlassPass 6: a solid piece's inner back face, nearest first: x: its normal, w: as above.
// Normals are in the eye's space, on an octahedron, 12 bits an axis in one float (whole numbers up to 2^24 are exact).

float packGlassNormal(vec3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 flat_ = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    vec2 steps = floor((flat_ * 0.5 + 0.5) * 4094.0 + 0.5);  // (an even count: straight ahead is exact)
    return steps.x * 4096.0 + steps.y;
}

vec3 unpackGlassNormal(float code) {
    vec2 flat_ = vec2(floor(code / 4096.0), mod(code, 4096.0)) / 2047.0 - 1.0;
    vec3 n     = vec3(flat_, 1.0 - abs(flat_.x) - abs(flat_.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

// position and normals in the eye's space; a pane's front is the face towards the eye.
vec4 glassFacts(int pass_, vec3 position, vec3 shaded, vec3 mesh, float roughness, bool solid) {
    float towards = pass_ == 5 && dot(mesh, position) > 0.0 ? -1.0 : 1.0;
    float alpha   = clamp(roughness * roughness, 0.0, 1.0);
    return vec4(packGlassNormal(shaded * towards), packGlassNormal(mesh * towards), alpha + (solid ? 2.0 : 0.0), -position.z);
}
