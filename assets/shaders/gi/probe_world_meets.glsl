// Rays into the probes of the world (gi::WorldCascades), one for each few pixels: on the screen as far as it shows what
// is there (probe_trace.comp's march), then through the voxels, then the sky.
// The side of voxel c of level k that a ray along d met.
int sideOf(int k, ivec3 c, vec3 d) {
    if (k < 0 || any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) return -1;
    if (voxMet >= 0) return voxMet;
    uint  m    = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
    int   side = -1;
    float most = 0.0;
    for (int a = 0; a < 3; ++a) {
        int s = 2 * a + (d[a] > 0.0 ? 0 : 1);
        if ((m & (1u << uint(s))) != 0u && d[a] * d[a] > most) most = d[a] * d[a], side = s;
    }
    return side;
}
// A place light landed at keeps the way it came by (in w, 12 and 11 bits): that way all is open, where by the foot of a
// wall the place itself may lie a hair past the floor as the voxels have it.
float cameBy(vec3 d) {
    vec3  a = abs(d) / (abs(d.x) + abs(d.y) + abs(d.z));
    vec2  s = vec2(d.x < 0.0 ? -1.0 : 1.0, d.z < 0.0 ? -1.0 : 1.0), q = d.y >= 0.0 ? a.xz * s : (1.0 - a.zx) * s;
    uvec2 u = uvec2(clamp((q * 0.5 + 0.5) * vec2(4095.0, 2047.0) + 0.5, vec2(0.0), vec2(4095.0, 2047.0)));
    return 1.0 + float(u.x | u.y << 12u);
}
vec3 wayBack(float w) {
    uint u = uint(w - 1.0);
    vec2 q = vec2(float(u & 4095u) / 4095.0, float(u >> 12u) / 2047.0) * 2.0 - 1.0;
    vec3 d = vec3(q.x, 1.0 - abs(q.x) - abs(q.y), q.y);
    if (d.y < 0.0) d.xz = (1.0 - abs(d.zx)) * vec2(d.x < 0.0 ? -1.0 : 1.0, d.z < 0.0 ? -1.0 : 1.0);
    return -normalize(d);
}
// How many ways the surfaces face in the voxel p is in, where it holds what the exact shapes do not have (else 0).
int sidesAt(int k, vec3 p) {
    uint m = voxSides(k, ivec3(floor((p - uVoxLevel[k].xyz) / voxSize(k))));
    return m >> 30u == 0u ? 0 : bitCount(m & 63u);
}
vec3 voxFaced = vec3(0.0);  // which way what the ray met faces
bool voxExact = false;       // it met one of the exact shapes
float voxWide = 0.0;         // over 0: how wide the ray is (its half width a metre), whoever takes it
uniform int   uHitExact;
uniform float uHitPre, uHitPreWas;
uniform vec3  uHitSunDir, uHitSunLight;
// Something stands between p and the sun: what stands still as it is, what moves as a box where it is now, the rest as
// the voxels have it.
bool sunWasStopped = false;  // ... the last frame, by what moves
bool sunStopped(vec3 p) {
    sunWasStopped = true;
    if (occludedStatic(p, p + uHitSunDir * 200.0)) return true;
    int   met = voxMet, moved = voxMoved, lv;  // (of the ray whose light this is)
    bool  back = voxBack, alone = voxAlone;
    ivec3 cell;
    float th;
    voxAlone = uWorldThenOn == 1;
    bool  stopped = voxMarchElse(p, uHitSunDir, 0.0, 200.0, lv, cell, th) || voxBack;
    voxAlone = alone, sunWasStopped = stopped;
    if (!stopped && uWorldThenOn == 1) sunWasStopped = voxMoverAt(p, uHitSunDir, 0.0, 200.0, true) < 200.0, stopped = voxMoverAt(p, uHitSunDir, 0.0, 200.0, false) < 200.0;
    voxMet = met, voxMoved = moved, voxBack = back;
    return stopped;
}
// What arrives over pi where a ray ended, at p on what faces n: the probes' light, and the sun's by a ray to it. sure: how
// well the probes know.
vec3 arrived = vec3(0.0);  // ... and what arrived there the last frame
// (Diagnostic, XH 14: the light of the lamp room's panel at p, by Lambert's formula, in place of the cells'.)
float lampFace(vec3 p, vec3 n, vec3 a, vec3 b, vec3 c, vec3 d) {
    if (dot(cross(b - a, d - a), p - a) <= 0.0) return 0.0;
    vec3  v[4] = vec3[4](normalize(a - p), normalize(b - p), normalize(c - p), normalize(d - p));
    float sum = 0.0;
    for (int i = 0; i < 4; ++i) { vec3 x = cross(v[i], v[(i + 1) & 3]); float l = length(x); if (l > 1e-7) sum += atan(l, dot(v[i], v[(i + 1) & 3])) * dot(x / l, n); }
    return abs(sum) * 0.15915494;
}
float lampLight(vec3 p, vec3 n) {
    p -= vec3(288.0, 0.0, 0.0);
    const float r = 0.6, y0 = 3.98, y1 = 4.0;
    float e = lampFace(p, n, vec3(-r, y0, -r), vec3(r, y0, -r), vec3(r, y0, r), vec3(-r, y0, r));
    e += lampFace(p, n, vec3(r, y0, -r), vec3(r, y1, -r), vec3(r, y1, r), vec3(r, y0, r));
    e += lampFace(p, n, vec3(-r, y0, r), vec3(-r, y1, r), vec3(-r, y1, -r), vec3(-r, y0, -r));
    e += lampFace(p, n, vec3(r, y0, r), vec3(r, y1, r), vec3(-r, y1, r), vec3(-r, y0, r));
    e += lampFace(p, n, vec3(-r, y0, -r), vec3(-r, y1, -r), vec3(r, y1, -r), vec3(r, y0, -r));
    return 6.0 * e;
}
vec3 arrivesAt(vec3 p, vec3 n, out float sure) {
    vec4  told = worldLight(p, n, 0), was = worldWas;  // (where the eye sees its cells are as fine as there)
    float fresh = worldFresh;
    if (uHitExact == 2) told = vec4(0.0);
    if (told.a < (uHitExact == 11 || uHitExact == 16 ? 0.02 : uHitExact == 13 || uHitExact == 17 ? 2.0 : 0.5)) {
        vec4  wide = worldLight(p, n, uWorldSecond);
        float own  = uHitExact == 11 || uHitExact == 16 ? smoothstep(0.0, 0.02, told.a) : uHitExact == 13 || uHitExact == 17 ? (wide.a > 0.02 ? 0.0 : 1.0) : smoothstep(0.0, 0.5, told.a);
        told = vec4(mix(wide.rgb, told.rgb, own), mix(wide.a, 1.0, own)), was = vec4(mix(worldWas.rgb, was.rgb, own), mix(worldWas.a, 1.0, own));
    }
    else if (fresh < 0.25) {  // (behind who stands before it: no ray starts there now, and it has the light of when it was seen)
        vec4  now = worldLight(p, n, uWorldSecond);
        float own = 1.0 - smoothstep(0.02, 0.25, worldFresh) * (1.0 - smoothstep(0.02, 0.25, fresh));
        told.rgb = mix(now.rgb, told.rgb, own), was.rgb = mix(worldWas.rgb, was.rgb, own);
    }
    float nl = dot(n, uHitSunDir);
    vec3  e  = told.rgb;
    arrived = was.a > 1e-3 ? was.rgb : e;
    sure = smoothstep(0.0, 0.5, told.a);
    if (uHitExact == 3) sure = 1.0, e = arrived = vec3(0.0);
    if (uHitExact == 9 || uHitExact == 11 || uHitExact == 13) sure = 1.0;
    if (uHitExact == 12) sure = 1.0, e = arrived = vec3(1.0);
    if (uHitExact >= 15 && uHitExact <= 17) sure = 1.0, e = arrived = vec3(0.0, told.r, lampLight(p, n));
    if (uHitExact >= 100) {
        int face = n.y > 0.5 ? 0 : n.y < -0.5 ? 1 : n.x > 0.5 ? 2 : n.x < -0.5 ? 3 : n.z > 0.5 ? 4 : 5, band = (uHitExact - 100) / 10;
        float in_ = face == (uHitExact - 100) % 10 && (band == 0 || int(p.y) + 1 == band) ? 1.0 : 0.0;
        sure = 1.0, e = arrived = vec3(0.0, told.r, lampLight(p, n)) * in_;
    }
    if (uHitExact == 14) sure = 1.0, e = arrived = vec3(lampLight(p, n));
    if (uHitExact == 10) e = arrived = vec3(1.0 - sure), sure = 1.0;
    if (uHitExact != 7 && nl > 0.0 && dot(uHitSunLight, uHitSunLight) > 0.0 && dot(p, p) >= 0.0) {
        bool stopped = sunStopped(p + n * 0.004);
        if (!stopped) e += uHitSunLight * nl * 0.31830989;
        if (!sunWasStopped) arrived += uHitSunLight * nl * 0.31830989;
    }
    return e;
}
// The light of the shape a ray met at p, worked out there: what it sends of its own, and of what arrives the share it
// gives back. byVoxel: the same as the voxels have it, where no probe knows.
vec3 lightWas = vec3(0.0);  // what that sent the last frame, where wasKnown (while uWorldThenOn is 1)
bool wasKnown = false;
vec3 shapeLight(OccluderShape s, vec3 p, vec3 n, vec3 byVoxel) {
    float sure;
    vec3  e = arrivesAt(p, n, sure);
    lightWas = mix(byVoxel, s.glow.rgb * uHitPreWas + s.color.rgb * arrived, sure), wasKnown = true;
    return mix(byVoxel, s.glow.rgb * uHitPre + s.color.rgb * e, sure);
}
// The same of what moves (no voxel has it).
vec3 moverLight(int i, vec3 p, vec3 n) {
    float sure;
    vec3  e = arrivesAt(p, n, sure);
    lightWas = uMovers[5 * i + 4].rgb * uHitPreWas + uMovers[5 * i + 3].rgb * arrived;
    return uMovers[5 * i + 4].rgb * uHitPre + uMovers[5 * i + 3].rgb * e;
}
// The light of the shape a ray met at p, which faces n: of the voxel that has that face. False: none has.
bool shapeTells(vec3 p, vec3 n, float radius, out vec3 light, out int lv, out ivec3 cell) {
    light = vec3(0.0), cell = ivec3(0), lv = voxLevelAt(p);
    if (lv < 0) return false;
    for (int i = 0; i < 3; ++i) {
        // (just inside of it; else a little out: a shape is a bevel smaller than what is drawn of it, and voxelized)
        vec3 q = p + n * (i == 0 ? -0.002 : i == 1 ? 0.02 : -0.03);
        cell = ivec3(floor((q - uVoxLevel[lv].xyz) / voxSize(lv)));
        uint  m    = voxSides(lv, cell);
        float most = 0.2;
        int   side = -1;
        for (int a = 0; a < 3; ++a) {
            int s = 2 * a + (n[a] > 0.0 ? 1 : 0);
            if ((m & (1u << uint(s))) != 0u && n[a] * n[a] > most) most = n[a] * n[a], side = s;
        }
        if (side < 0) continue;
        voxMet = side;
        light  = max(voxRadianceCone(lv, cell, q, -n, radius), vec3(0.0));
        return true;
    }
    return false;
}
// Whether what a ray met (in level lv) is there as it is: one of the exact shapes, or what moves.
bool onto(int lv) { return voxExact || (lv < 0 && voxMoved >= 0); }
// What the voxels have for a ray from p, off its surface already: 2 light, 0 nothing in the way, 3 nothing to be told: it
// met a surface from behind, so it came from inside a wall. open: a way in which all is open for `clear` m. size: of
// the cell that takes the ray.
uniform float uFirst;
// Where the surface itself is that p stands off from (w 0: not told). The exact shapes are met from there: as far off as the
// voxels need, a ray in a gap of a few centimetres has a tenth of it behind it.
vec4 voxStart = vec4(0.0);
vec3 voxAt = vec3(0.0);  // where it met something
uniform float uGives;
float voxGives = 1.0;  // how much of the light what it met gives back, where that is known
int voxelsTell(vec3 p, vec3 d, float past, float far, vec3 open, float clear, float size, out vec3 light, out float dist, out int lv, out ivec3 cell) {
    int   k = voxLevelAt(p);
    float th;
    light = vec3(0.0), dist = far, voxBack = voxExact = wasKnown = false, voxGives = 1.0;
    // What stands still as it is, and what else there is before it from the voxels.
    int   shape = -1;
    vec3  start = voxStart.w > 0.0 ? voxStart.xyz : p;
    float solid = closestStaticShape(start, d, far, shape);
    if (shape >= 0 && solid <= 0.0 && voxStart.w > 0.0) start = p, solid = closestStaticShape(p, d, far, shape);
    if (shape >= 0 && solid <= 0.0) { lv = -1, cell = ivec3(0); return 3; }
    bool  met = voxMarchElse(p, d, past, solid, lv, cell, th);
    // (By an inside corner the place may lie a hair past the other surface as the voxels have it, and a ray that all
    // but slides along a roof may pass between two voxels that have it a hair apart: through a wall thinner than a
    // voxel both were out. What they see out there must be seen from further off the surface too.)
    if (!met && !voxBack && shape < 0 && (min(abs(d.x), min(abs(d.y), abs(d.z))) < 0.03 || (k >= 0 && max(sidesAt(k, p), sidesAt(k, p + d * 0.75 * voxSize(k))) > 1))) {
        p += open * clear;
        met = voxMarchElse(p, d, past, far, lv, cell, th);
    }
    vec3 a = abs(d);
    if (!met && !voxBack && shape < 0 && min(a.x, min(a.y, a.z)) < 0.01) {
        // (Still nothing: leaning as little the other way it must see out as well, or it slid along a roof.)
        vec3  lean = vec3(a.x < 0.01 ? -d.x : d.x, a.y < 0.01 ? -d.y : d.y, a.z < 0.01 ? -d.z : d.z);
        int   l;
        ivec3 c;
        if (voxMarchElse(p, lean, past, 16.0, l, c, th) || voxBack) { lv = -1; return 3; }
    }
    // (However far off that surface is: a ray that all but slides along a wall is in it for metres.)
    if (voxBack || (!met && shape < 0)) { lv = -1; return voxBack ? 3 : 0; }
    if (!met) th = solid;
    // (as wide as a quarter of a direction of the cascade that takes it)
    float ends = uFirst * size, mip = th <= ends ? 8.0 : th <= 4.0 * ends ? 16.0 : th <= 16.0 * ends ? 32.0 : 64.0;
    float tanHalf = voxWide > 0.0 ? voxWide : sqrt(max(2.0 * mip * mip - 1.0, 0.0)) / max(mip * mip - 1.0, 1e-3);
    dist = th, voxExact = !met;
    voxAt = (met ? p : start) + d * th;
    if (!met) {
        voxFaced = occNormal(uOccShapes[shape], voxAt);
        if (uOccShapes[shape].color.a > 0.5) voxGives = max(uOccShapes[shape].color.r, max(uOccShapes[shape].color.g, uOccShapes[shape].color.b));
        bool told = shapeTells(voxAt, voxFaced, tanHalf * th, light, lv, cell);
        if (uHitExact > 0 && uOccShapes[shape].color.a > 0.5) light = shapeLight(uOccShapes[shape], voxAt, voxFaced, light), told = true;
        if (told) return 2;
        lv = -1;
        return 3;
    }
    if (lv < 0 && voxMoved >= 0) {
        voxFaced = voxMoverFaces(voxMoved, p + d * th), light = moverLight(voxMoved, p + d * th, voxFaced);
        return 2;
    }
    light = max(voxRadianceCone(lv, cell, p + d * (th + 0.05 * voxSize(lv)), d, tanHalf * th), vec3(0.0));
    int side = sideOf(lv, cell, d);
    if (side >= 0) voxFaced = voxPlane(lv, cell, side).xyz;
    return 2;
}
