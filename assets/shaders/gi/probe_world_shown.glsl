// What the last frame shows of a place.
uniform sampler2D uDepth, uNormal, uMoved, uHistory, uHistoryGeo;
uniform float uHistoryScale, uHistoryDepth;
uniform mat4  uViewProj, uPrevViewProj;
uniform vec2  uProj;
float edgeFade(vec2 uv) { vec2 v = clamp(abs(uv * 2.0 - 1.0) * 5.0 - 4.0, 0.0, 1.0); return clamp(1.0 - dot(v, v), 0.0, 1.0); }
float sceneAhead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }
// The light p had on the last frame, where that frame shows it (p is on the screen at `at` now).
bool shownLight(vec3 p, vec2 at, float grain, out vec3 light) {
    vec4 was = uPrevViewProj * vec4(p - textureLod(uMoved, at, 0.0).xyz, 1.0);
    vec2 old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
    light = vec3(0.0);
    if (was.w <= 0.05 || min(edgeFade(at), edgeFade(old)) < max(grain, 1e-3)) return false;
    float then = textureLod(uHistoryGeo, old, 0.0).w;
    if (then <= 0.0 || abs(1.0 / then - 1.0 / was.w) >= uHistoryDepth * mix(0.5, 2.0, grain)) return false;
    light = textureLod(uHistory, old, 0.0).rgb * uHistoryScale;
    return !any(isnan(light)) && !any(isinf(light));
}
uint  grainOf = 0u;  // 1: the last frame's
float grainAt(vec2 at) { return fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715))) + float((uFrame - grainOf) % 64u) * 0.618034); }
// The same for a place met by a ray, which the screen shows or not. (Not of a mirror: its picture there is what it shows
// the eye.)
bool shownAt(vec3 p, float grain, out vec3 light) {
    vec4 c  = uViewProj * vec4(p, 1.0);
    vec2 at = c.xy / max(c.w, 1e-4) * 0.5 + 0.5;
    light   = vec3(0.0);
    return c.w > 0.05 && all(greaterThan(at, vec2(0.0))) && all(lessThan(at, vec2(1.0))) && abs(sceneAhead(at) - c.w) < 0.02 + 0.004 * c.w &&
           textureLod(uNormal, at, 0.0).w < 1.05 && shownLight(p, at, grain, light);
}
