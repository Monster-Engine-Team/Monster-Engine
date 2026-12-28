#ifndef PACKED_SURFACE_GLSL
#define PACKED_SURFACE_GLSL
// A surface kept whole in four whole numbers a pixel (GBufferPass's surface target), to be lit after all of its
// kind is drawn: its depth, its normal, its colour (as sRGB, near enough) and roughness, and the rest
// (`rare`: the line of a table with what is one for its whole material and seldom set).
const float kSameDepth = 1.5 / 16777216.0;  // two depths within a step and a half of a 24-bit buffer: the same surface

vec2 psFold(vec3 n) {  // a direction on a square (an octahedron unfolded)
    vec2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    return n.z >= 0.0 ? p : (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
}
vec3 psUnfold(vec2 p) {
    vec3 n = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

uvec4 packSurface(MaterialInputs m, vec3 normal, float translucency, float rare, float depth) {
    return uvec4(floatBitsToUint(depth), packSnorm2x16(psFold(normal)), packUnorm4x8(vec4(pow(m.baseColor.rgb, vec3(1.0 / 2.2)), m.roughness)),
                 packUnorm4x8(vec4(m.ambientOcclusion, m.metallic, translucency, rare / 255.0)));
}

void unpackSurface(uvec4 p, inout MaterialInputs m, out vec3 normal, out float translucency, out int rare) {
    vec4 colour = unpackUnorm4x8(p.z), rest = unpackUnorm4x8(p.w);
    normal             = psUnfold(unpackSnorm2x16(p.y));
    m.normal           = normal;
    m.baseColor        = vec4(pow(colour.rgb, vec3(2.2)), 1.0);
    m.roughness        = colour.a;
    m.ambientOcclusion = rest.x;
    m.metallic         = rest.y;
    m.emissive         = vec4(0.0, 0.0, 0.0, 1.0);
    translucency       = rest.z;
    rare               = int(p.w >> 24u);
}
#endif
