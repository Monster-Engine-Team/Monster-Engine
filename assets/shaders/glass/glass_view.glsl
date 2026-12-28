// The eye's geometry, shared by the steps of RoughGlass. The eye looks down -z; distances are along that axis.
uniform mat4 uProjection;
uniform vec2 uPictureSize;  // pixels

vec3 rayThrough(vec2 uv) {  // reaches 1 m along the axis
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3((ndc.x + uProjection[2][0]) / uProjection[0][0], (ndc.y + uProjection[2][1]) / uProjection[1][1], -1.0);
}

vec2 placeOnScreen(vec3 p) {
    vec2 ndc = vec2(uProjection[0][0] * p.x, uProjection[1][1] * p.y) / -p.z - vec2(uProjection[2][0], uProjection[2][1]);
    return ndc * 0.5 + 0.5;
}

float metresAhead(float depth) { return uProjection[3][2] / (depth * 2.0 - 1.0 + uProjection[2][2]); }
