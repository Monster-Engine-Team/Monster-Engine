#version 430 core
// How much of a ghost's light reaches this place on the film: the way back to the front of the lens, then whether that ray
// clears each opening. The edges are as soft as the light is wide.
flat in vec3  vLight;
flat in vec2  vSlope;
flat in vec2  vOnSensor;
flat in float vSpread;
flat in int   vGhost;
in vec2       vAt;
out vec4      Out;

uniform sampler2D uLens;
uniform int       uBlades;
uniform float     uPixel;

float fromMiddle(vec2 p, bool iris) {
    float r = length(p);
    if (!iris || uBlades < 3 || r < 1e-5) return r;
    float half_ = 3.14159265 / float(uBlades), turn = mod(atan(p.x, p.y) + half_, 2.0 * half_) - half_;
    // The blades' straight edges, their corners where the round iris would be.
    return r * cos(turn) / cos(half_);
}

void main() {
    vec2  height = (vAt - vOnSensor.y * vSlope) / vOnSensor.x;
    float passes = 1.0;
    int   count  = int(texelFetch(uLens, ivec2(0, vGhost), 0).z);
    for (int i = 0; i < count; ++i) {
        vec4  o    = texelFetch(uLens, ivec2(2 + i, vGhost), 0);
        float soft = abs(o.y - o.x * vOnSensor.y / vOnSensor.x) * vSpread + abs(o.x / vOnSensor.x) * uPixel;
        passes *= smoothstep(-soft, soft, o.z - fromMiddle(o.x * height + o.y * vSlope, o.w > 0.5));
    }
    if (passes <= 0.0) discard;
    Out = vec4(vLight * passes, 1.0);
}
