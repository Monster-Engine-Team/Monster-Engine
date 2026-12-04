// =============================================================================
// Swells on open water: a sum of Gerstner waves (engine OceanWaves, the same sums the CPU does
// for what floats; OceanSurface::Apply sets these). The water at rest at `rest` (x, z) goes round
// as each wave passes: up and down by its height, to and fro along its way by chop times that.
// Over shallow ground the waves are cut down to what the depth holds (the shoal factor: 1 deep
// water .. 0 dry), worked out where the mesh is moved (OW_VERTEX: the floor's heights are read
// there) and handed on to the shading.
// =============================================================================

uniform int  uWaveCount;    // 0: no swells (a flat surface)
uniform vec4 uWaveA[8];     // xy its way (unit), z k = 2 pi / length (1/m), w height, middle to crest (m)
uniform vec4 uWaveB[8];     // x omega (rad/s), y phase (rad)
uniform vec4 uWaveShape;    // x level (m), y chop, z the fold whitecaps start at, w the heights' sum (m)
uniform vec4 uWaveBounds;   // xy where the water starts (x, z), zw where it ends

#ifdef OW_VERTEX
uniform sampler2D uWaveFloor;  // the ground's height under the water (m), one texel a grid point, held at its edges
uniform int  uWaveFloorOn;
uniform vec4 uWaveFloorRect;   // xy the grid's corner (x, z), z its spacing (m)

float owSwellShoal(vec2 rest) {
    if (uWaveFloorOn != 1 || uWaveShape.w <= 0.0) return 1.0;
    vec2 size = vec2(textureSize(uWaveFloor, 0));
    vec2 g    = (rest - uWaveFloorRect.xy) / uWaveFloorRect.z;  // (off the grid: as at its edge)
    float depth = uWaveShape.x - textureLod(uWaveFloor, (g + 0.5) / size, 0.0).r;
    if (depth <= 0.0) return 0.0;
    // A crest stands at most about 0.4 of the depth over the level (H/d ~ 0.78); a soft cap.
    float r = 0.4 * depth / uWaveShape.w;
    return r / pow(1.0 + r * r * r * r, 0.25);
}

// Where the water from `rest` is now. `spacing`: m between the mesh's points here; a wave shorter
// than about five of them is left out of the shape (it would only shimmer).
vec3 owSwellPoint(vec2 rest, float t, float shoal, float spacing) {
    vec3 p = vec3(rest.x, uWaveShape.x, rest.y);
    for (int i = 0; i < uWaveCount; ++i) {
        vec4  A    = uWaveA[i];
        float keep = 1.0 - smoothstep(0.12, 0.22, spacing * A.z / 6.2831853);
        float th   = A.z * dot(A.xy, rest) - uWaveB[i].x * t + uWaveB[i].y;
        float a    = shoal * A.w * keep;
        p.xz += uWaveShape.y * a * A.xy * cos(th);
        p.y  += a * sin(th);
    }
    return p;
}
#endif

// The swells' normal at the water from `rest`, and the fold of its face (1 flat .. 0 folding over:
// the Jacobian of the water's sideways motion). Waves finer than the pixel (`fp` m) are dropped
// and the variance of their slope goes into `lost` (it roughens the water instead).
void owSwellSurface(vec2 rest, float t, float shoal, float fp, out vec3 n, out float fold, out float lost) {
    vec3 tx = vec3(1.0, 0.0, 0.0), tz = vec3(0.0, 0.0, 1.0);
    lost    = 0.0;
    for (int i = 0; i < uWaveCount; ++i) {
        vec4  A   = uWaveA[i];
        float vis = 1.0 - smoothstep(0.25, 1.0, fp * 4.0 * A.z / 6.2831853);
        float th  = A.z * dot(A.xy, rest) - uWaveB[i].x * t + uWaveB[i].y;
        float ak  = shoal * A.w * A.z;
        float S = sin(th), C = cos(th);
        float q = uWaveShape.y * ak * S * vis;
        tx += vec3(-q * A.x * A.x, ak * vis * A.x * C, -q * A.x * A.y);
        tz += vec3(-q * A.x * A.y, ak * vis * A.y * C, -q * A.y * A.y);
        lost += 0.5 * ak * ak * (1.0 - vis);
    }
    n    = normalize(cross(tz, tx));
    fold = tx.x * tz.z - tx.z * tz.x;
}

// The fold alone (the whitecaps' trail looks back at it).
float owSwellFold(vec2 rest, float t, float shoal) {
    float xx = 1.0, zz = 1.0, xz = 0.0;
    for (int i = 0; i < uWaveCount; ++i) {
        vec4  A  = uWaveA[i];
        float th = A.z * dot(A.xy, rest) - uWaveB[i].x * t + uWaveB[i].y;
        float q  = uWaveShape.y * shoal * A.w * A.z * sin(th);
        xx -= q * A.x * A.x;
        zz -= q * A.y * A.y;
        xz -= q * A.x * A.y;
    }
    return xx * zz - xz * xz;
}
