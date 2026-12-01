#version 430 core
// =============================================================================
// A particle (SceneRenderer::ParticleData): a quad turned to face the eye, made of
// four corners from gl_VertexID, one instance a particle. A particle with a
// streak (sparks, drops) is drawn long along the way it moves, as the eye sees
// that way: the path it covers in `stretch` seconds, behind it.
// =============================================================================
layout(location = 0) in vec4 aPosSize;   // xyz: world position, w: radius (m)
layout(location = 1) in vec4 aColor;     // rgb: colour, a: opacity
layout(location = 2) in vec4 aLightEm;   // rgb: light the caller adds, a: how much it glows
layout(location = 3) in vec4 aVelKind;   // xyz: m/s, w: kind
layout(location = 4) in vec4 aMisc;      // x: turn (rad), y: age 0..1, z: seed, w: streak (s)

uniform mat4 uView;
uniform mat4 uProj;
uniform vec3 uEye;

out vec2      vUV;      // -1..1 across the quad
out vec4      vColor;
out vec4      vLightEm;
flat out float vKind;
out vec4      vMisc;
out vec3      vWorld;
out vec3      vSide;    // the quad's own right and up, in the world (for the light's way across it)
out vec3      vUp;
out float     vLong;    // a streak's length over its width (1: round)
out float     vRadius;

void main() {
    vec2  c    = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0 - 1.0;
    vec3  p    = aPosSize.xyz;
    float s    = max(aPosSize.w, 1e-4);
    // A bullet's trace is a few millimetres wide: far off, thinner than a pixel, it would flicker
    // in and out of the picture. It is drawn no thinner than a pixel or so, and dimmer by as much
    // as it was widened, so that it is as bright in all as it would have been.
    float thin = 1.0;
    if (aVelKind.w > 6.5) {
        float least = length(p - uEye) * 0.0045;
        if (s < least) thin = s / least, s = least;
    }
    vec3  fwd  = normalize(p - uEye);
    vec3  right = vec3(uView[0][0], uView[1][0], uView[2][0]);
    vec3  up    = vec3(uView[0][1], uView[1][1], uView[2][1]);
    vec3  world;
    vLong = 1.0;
    vec3  d   = aVelKind.xyz * aMisc.w;
    vec3  dp  = d - fwd * dot(d, fwd);
    float len = length(dp);
    if (aMisc.w > 0.0 && len > s * 0.5) {
        vec3  axis = dp / len;
        vec3  side = normalize(cross(axis, fwd));
        float half_ = len * 0.5 + s;
        world  = p - d * 0.5 + side * (c.x * s) + axis * (c.y * half_);
        vLong  = half_ / s;
        vSide  = side, vUp = axis;
    } else {
        float a = aMisc.x;
        vec2  r = vec2(c.x * cos(a) - c.y * sin(a), c.x * sin(a) + c.y * cos(a));
        world   = p + (right * r.x + up * r.y) * s;
        vSide   = right * cos(a) + up * sin(a);
        vUp     = -right * sin(a) + up * cos(a);
    }
    vUV      = c;
    vColor   = aColor;
    vColor.a *= thin;
    vLightEm = aLightEm;
    vKind    = aVelKind.w;
    vMisc    = aMisc;
    vWorld   = world;
    vRadius  = s;
    gl_Position = uProj * uView * vec4(world, 1.0);
}
