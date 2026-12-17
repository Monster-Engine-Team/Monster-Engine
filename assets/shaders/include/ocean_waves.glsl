// =============================================================================
// Swells on open water: a sum of Gerstner waves (engine OceanWaves, the same sums the CPU does
// for what floats; OceanSurface::Apply sets these). The water at rest at `rest` (x, z) goes round
// as each wave passes: up and down by its height, to and fro along its way by chop times that.
// Near a shore (the shore's buffer, OceanWaves::Shape) each wave is as the floor makes it there:
// its phase held back (it slows down and turns), its height (grown coming in, cut down where it
// breaks), its wave vector, the water going to and fro further than it rises in the shallows
// (1 / tanh(k d)), the crests leaning forward where they break, round a mean level raised over the
// surf. Without the buffer, over a floor (its texture, read where the mesh is moved: OW_VERTEX) the
// old cap: a crest at most about 0.4 of the depth (the shoal factor).
// =============================================================================

uniform int  uWaveCount;    // 0: no swells (a flat surface)
uniform vec4 uWaveA[32];    // xy its way (unit), z k = 2 pi / length (1/m) over deep water, w height (m)
uniform vec4 uWaveB[32];    // x omega (rad/s), y phase (rad)
uniform vec4 uWaveShape;    // x level (m), y chop, z the fold whitecaps start at, w the heights' sum (m)
uniform vec4 uWaveBounds;   // xy where the water starts (x, z), zw where it ends

// The shore, grid point by grid point, layer by layer: per wave (phase less the deep water's,
// height over the deep water's, wave vector x, z); then one for all of them (set-up m, breaking
// 0..1, depth m, significant height m). Filtered by the sampler, held at its edges.
layout(binding = 40) uniform sampler2DArray uWaveShoreTex;  // (OceanSurface::kShoreUnit)
uniform int  uWaveShoreOn;
uniform vec4 uWaveShoreRect;  // xy the grid's corner (x, z), z 1 / its spacing, w the layer of all the waves
uniform vec4 uWaveShoreSize;  // x columns, y rows

const float kOwThin      = 0.12;  // (OceanWaves.cpp: kThin, kOrbitMost, kLean)
const float kOwOrbitMost = 2.5;
const float kOwLean      = 0.7;

vec4 owShoreAt(int layer, vec2 p) {
    vec2 g = clamp((p - uWaveShoreRect.xy) * uWaveShoreRect.z, vec2(0.0), uWaveShoreSize.xy - 1.0);
    return textureLod(uWaveShoreTex, vec3((g + 0.5) / uWaveShoreSize.xy, float(layer)), 0.0);
}

// What is the same for every wave at `rest`: set-up, breaking, depth, significant height (none: 0).
vec4 owShoreAll(vec2 rest) { return uWaveShoreOn == 1 ? owShoreAt(int(uWaveShoreRect.w), rest) : vec4(0.0, 0.0, 1e3, 0.0); }

// Whether the shore changes the waves at `rest`: not where every wave there and at the grid's
// points round it is as on the deep sea (the layer after all of them: OceanSurface::UploadShore).
bool owShoreShapes(vec2 rest) { return uWaveShoreOn == 1 && owShoreAt(int(uWaveShoreRect.w) + 1, rest).r < 0.9999; }

// Wave i at `rest`: its phase there (less omega t), height, wave vector, orbit and lean (over the
// height). `shoal`: the old cap's factor, without the shore. `shore`: owShoreShapes there.
void owSwellLocal(int i, vec2 rest, vec4 all, float shoal, bool shore, out float th0, out float amp, out vec2 k, out float orbit, out float lean) {
    vec4 A = uWaveA[i];
    th0    = A.z * dot(A.xy, rest) + uWaveB[i].y;
    if (shore) {
        vec4  s  = owShoreAt(i, rest);
        float kl = max(length(s.zw), 1e-5);
        th0  += s.x;
        amp   = A.w * s.y;
        k     = s.zw;
        orbit = min(uWaveShape.y / tanh(max(kl * max(all.z, kOwThin), 1e-3)), max(uWaveShape.y, kOwOrbitMost));
        lean  = kOwLean * all.y * orbit;
    } else {
        amp   = shoal * A.w;
        k     = A.xy * A.z;
        orbit = uWaveShape.y;
        lean  = 0.0;
    }
}

#ifdef OW_VERTEX
uniform sampler2D uWaveFloor;  // the ground's height under the water (m), one texel a grid point, held at its edges
uniform int  uWaveFloorOn;
uniform vec4 uWaveFloorRect;   // xy the grid's corner (x, z), z its spacing (m)

float owSwellShoal(vec2 rest) {
    if (uWaveShoreOn == 1 || uWaveFloorOn != 1 || uWaveShape.w <= 0.0) return 1.0;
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
    vec4 all   = owShoreAll(rest);
    bool shore = owShoreShapes(rest);
    vec3 p     = vec3(rest.x, uWaveShape.x + all.x, rest.y);
    for (int i = 0; i < uWaveCount; ++i) {
        float th0, amp, orbit, lean;
        vec2  k;
        owSwellLocal(i, rest, all, shoal, shore, th0, amp, k, orbit, lean);
        float kl   = max(length(k), 1e-6);
        float keep = 1.0 - smoothstep(0.12, 0.22, spacing * kl / 6.2831853);
        float th   = th0 - uWaveB[i].x * t;
        float a    = amp * keep, S = sin(th), C = cos(th);
        p.xz += a * (orbit * C + lean * S) * (k / kl);
        p.y  += a * S;
    }
    return p;
}
#endif

// The swells' normal at the water from `rest`, and the fold of its face (1 flat .. 0 folding over:
// the Jacobian of the water's sideways motion) now and 0.8, 1.9 and 3.4 s before (`before`: where a
// crest spilled a moment ago the foam is still on the water). Waves finer than the pixel (`fp` m)
// are dropped and the variance of their slope goes into `lost` (it roughens the water instead).
// `all`: the shore's numbers there (set-up, breaking, depth, significant height).
void owSwellSurface(vec2 rest, float t, float shoal, float fp, out vec3 n, out float fold, out vec3 before, out float lost, out vec4 all) {
    vec3 tx = vec3(1.0, 0.0, 0.0), tz = vec3(0.0, 0.0, 1.0);
    vec3 xx = vec3(1.0), zz = vec3(1.0), xz = vec3(0.0);
    const vec3 ago = vec3(0.8, 1.9, 3.4);
    lost = 0.0;
    all  = owShoreAll(rest);
    bool shore = owShoreShapes(rest);
    for (int i = 0; i < uWaveCount; ++i) {
        float th0, amp, orbit, lean;
        vec2  k;
        owSwellLocal(i, rest, all, shoal, shore, th0, amp, k, orbit, lean);
        float kl  = max(length(k), 1e-6);
        vec2  u   = k / kl;
        float vis = 1.0 - smoothstep(0.25, 1.0, fp * 4.0 * kl / 6.2831853);
        float th  = th0 - uWaveB[i].x * t;
        float S = sin(th), C = cos(th);
        float a = amp * vis;
        float g = a * (-orbit * S + lean * C);
        tx += vec3(g * u.x * k.x, a * C * k.x, g * u.y * k.x);
        tz += vec3(g * u.x * k.y, a * C * k.y, g * u.y * k.y);
        vec3 th3 = th + uWaveB[i].x * ago;
        vec3 g3  = amp * (-orbit * sin(th3) + lean * cos(th3));
        xx += g3 * (u.x * k.x);
        zz += g3 * (u.y * k.y);
        xz += g3 * (u.x * k.y);
        lost += 0.5 * amp * amp * kl * kl * (1.0 - vis);
    }
    n      = normalize(cross(tz, tx));
    fold   = tx.x * tz.z - tx.z * tz.x;
    before = xx * zz - xz * xz;
}
