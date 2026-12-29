#pragma once
// The shaders of VkGlOverdraw.cpp. Binding points past those GL has (16 and on) are the backend's own.

namespace se::vkgl::overdraw {

constexpr int kDrawBlock = 15, kCounts = 16, kDepth = 17, kTrueDepth = 18, kResults = 19, kView = 20;
constexpr int kResultWords = 24;  // a pass

// In front of a program's fragment shader, in place of its #version line: the interlock needs a late one.
constexpr const char* kCountHead = R"(#version 460 core
#extension GL_ARB_fragment_shader_interlock : require
#extension GL_KHR_shader_subgroup_quad : require
#define main seDrawnMain
bool seOdCut = false;
#define discard seOdCut = true
)";

// Behind it. SE_OD_RUNS: the shader runs too, as it may cut the fragment out (that only sets seOdCut: a fragment that ends cannot count);
// SE_OD_WRITES_DEPTH: the depth is what it writes. One fragment of a pixel at a time, in the order the triangles were drawn, as the
// depth test has it.
constexpr const char* kCountTail = R"(
#undef main
layout(pixel_interlock_ordered) in;
layout(std140, binding = 15) uniform SeOdDraw { uvec4 seOdDraw; };  // width, depth: 0 none, 1 float, 2 24 bits; function; writes
layout(std430, binding = 16) coherent buffer SeOdCounts { uvec2 seOdCounts[]; };
layout(std430, binding = 17) coherent buffer SeOdDepth { uint seOdDepth[]; };

uint seOdStored(float z) { return seOdDraw.y == 2u ? uint(round(clamp(z, 0.0, 1.0) * 16777215.0)) : floatBitsToUint(clamp(z, 0.0, 1.0)); }

bool seOdPasses(uint now, uint was) {  // (floats from 0 to 1 order as their bits do)
    if (seOdDraw.y == 0u) return true;
    switch (seOdDraw.z) {
        case 0u: return false;
        case 1u: return now < was;
        case 2u: return now == was;
        case 3u: return now <= was;
        case 4u: return now > was;
        case 5u: return now != was;
        case 6u: return now >= was;
    }
    return true;
}

uint seOdAdd(uint a, uint b) {  // two halves, each up to 65535
    return min((a & 0xffffu) + (b & 0xffffu), 0xffffu) | (min((a >> 16) + (b >> 16), 0xffffu) << 16);
}

void main() {
#ifdef SE_OD_RUNS
    seDrawnMain();
#endif
#ifdef SE_OD_WRITES_DEPTH
    const uint now = seOdStored(gl_FragDepth);
#else
    const uint now = seOdStored(gl_FragCoord.z);
#endif
    const uint at   = uint(gl_FragCoord.x) + uint(gl_FragCoord.y) * seOdDraw.x;
    const bool here = !gl_HelperInvocation;
    beginInvocationInterlockARB();
    const bool passes = here && seOdPasses(now, seOdDepth[at]);
#ifdef SE_OD_WRITES_DEPTH
    const bool shaded = here;
#else
    const bool shaded = passes;
#endif
    uint block = shaded ? 1u : 0u;
    block += subgroupQuadSwapHorizontal(block);
    block += subgroupQuadSwapVertical(block);
    if (here) {
        const bool  written = passes && !seOdCut;
        const uvec2 c       = seOdCounts[at];
        seOdCounts[at] = uvec2(seOdAdd(c.x, 1u | (shaded ? 0x10000u : 0u)), seOdAdd(c.y, (written ? 1u : 0u) | (shaded ? (12u / block) << 16 : 0u)));
        if (written && seOdDraw.y != 0u && seOdDraw.w != 0u) seOdDepth[at] = now;
    }
    endInvocationInterlockARB();
}
)";

// The counted depth against the target's own, and that in its place.
constexpr const char* kCompare = R"(#version 460 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(std140, binding = 15) uniform SeOdDraw { uvec4 seOdDraw; };  // width, height, pass, 1: compare
layout(std430, binding = 17) buffer SeOdDepth { uint seOdDepth[]; };
layout(std430, binding = 18) readonly buffer SeOdTrueDepth { uint seOdTrue[]; };
layout(std430, binding = 19) buffer SeOdResults { uint seOdResults[]; };
uniform uint uMask;
void main() {
    if (any(greaterThanEqual(gl_GlobalInvocationID.xy, seOdDraw.xy))) return;
    const uint at = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * seOdDraw.x;
    const uint is = seOdTrue[at] & uMask;
    if (seOdDraw.w != 0u && seOdDepth[at] != is) atomicAdd(seOdResults[seOdDraw.z * 24u + 10u], 1u);
    seOdDepth[at] = is;
}
)";

// A pass's counts added up, into the view if it is looked at, and cleared for the next.
constexpr const char* kAddUp = R"(#version 460 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(std140, binding = 15) uniform SeOdDraw { uvec4 seOdDraw; };  // width, height, pass, 1: into the view
layout(std430, binding = 16) buffer SeOdCounts { uvec2 seOdCounts[]; };
layout(std430, binding = 19) buffer SeOdResults { uint seOdResults[]; };
layout(std430, binding = 20) buffer SeOdView { uvec4 seOdViewHead; uvec2 seOdView[]; };
shared uint sums[4], pixels, most[2], times[8];

uint add16(uint a, uint b) { return min((a & 0xffffu) + (b & 0xffffu), 0xffffu) | (min((a >> 16) + (b >> 16), 0xffffu) << 16); }
void total(uint word, uint v) {  // 64 bits
    const uint was = atomicAdd(seOdResults[word], v);
    if (was + v < was) atomicAdd(seOdResults[word + 1u], 1u);
}

void main() {
    if (gl_LocalInvocationIndex == 0u) {
        for (int i = 0; i < 4; ++i) sums[i] = 0u;
        for (int i = 0; i < 8; ++i) times[i] = 0u;
        pixels = 0u, most[0] = 0u, most[1] = 0u;
    }
    memoryBarrierShared();
    barrier();
    if (all(lessThan(gl_GlobalInvocationID.xy, seOdDraw.xy))) {
        const uint  at = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * seOdDraw.x;
        const uvec2 c  = seOdCounts[at];
        if (c.x != 0u) {
            const uint layers = c.x & 0xffffu, shaded = c.x >> 16;
            atomicAdd(pixels, 1u);
            atomicAdd(sums[0], layers), atomicAdd(sums[1], shaded), atomicAdd(sums[2], c.y & 0xffffu), atomicAdd(sums[3], c.y >> 16);
            atomicMax(most[0], layers), atomicMax(most[1], shaded);
            atomicAdd(times[shaded <= 4u ? shaded : shaded <= 8u ? 5u : shaded <= 16u ? 6u : 7u], 1u);
            seOdCounts[at] = uvec2(0u);
        }
        if (seOdDraw.w != 0u) seOdView[at] = uvec2(add16(seOdView[at].x, c.x), add16(seOdView[at].y, c.y));
    }
    memoryBarrierShared();
    barrier();
    if (gl_LocalInvocationIndex == 0u) {
        const uint to = seOdDraw.z * 24u;
        if (pixels != 0u) {
            for (uint i = 0u; i < 4u; ++i) total(to + i * 2u, sums[i]);
            atomicAdd(seOdResults[to + 8u], pixels);
            atomicMax(seOdResults[to + 11u], most[0]), atomicMax(seOdResults[to + 12u], most[1]);
            for (uint i = 0u; i < 8u; ++i) atomicAdd(seOdResults[to + 13u + i], times[i]);
        }
        if (gl_WorkGroupID == uvec3(0u) && seOdDraw.w != 0u) seOdViewHead = uvec4(seOdDraw.xy, seOdViewHead.z + 1u, 0u);
    }
}
)";

}  // namespace se::vkgl::overdraw
