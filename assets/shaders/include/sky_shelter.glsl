#ifndef SKY_SHELTER_GLSL
#define SKY_SHELTER_GLSL

uniform int uShelters;
uniform mat4 uRoomA, uRoomB;

// Parameterize the eye-to-surface segment by [0,1]. Its sheltered part still
// absorbs light but only scatters the share of daylight admitted by the room.
float sheltered(mat4 room, vec3 ray) {
    vec3 o = (room * vec4(uCameraPos, 1.0)).xyz;
    vec3 d = mat3(room) * ray;
    vec3 inv = mix(-1.0 / max(abs(d), vec3(1e-7)), 1.0 / max(abs(d), vec3(1e-7)), greaterThanEqual(d, vec3(0.0)));
    vec3 a = (-1.0 - o) * inv, b = (1.0 - o) * inv;
    vec3 lo = min(a, b), hi = max(a, b);
    float start = max(0.0, max(lo.x, max(lo.y, lo.z)));
    float end = min(1.0, min(hi.x, min(hi.y, hi.z)));
    vec3 away = max(abs(o) - 1.0, vec3(0.0));
    return max(0.0, end - start) * room[3].w * (1.0 - smoothstep(1.0, 4.0, dot(away, away)));
}

float daylightShare(vec3 ray) {
    float cover = 0.0;
    if (uShelters > 0) cover = sheltered(uRoomA, ray);
    if (uShelters > 1) cover += sheltered(uRoomB, ray);
    return max(0.0, 1.0 - cover);
}
#endif
