#include "engine/renderer/gi/StageViews.h"

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/SplitCascades.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

// The pixel's surface; where there is none the picture stays as it is.
const char* kSurfaceGlsl = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uNormal, uPicture;
uniform mat4  uInvViewProj;
uniform ivec2 uScreen;
uniform int   uView;
bool surfaceAt(ivec2 px, out vec3 p, out vec3 n) {
    float depth = texelFetch(uDepth, px, 0).r;
    n = texelFetch(uNormal, px, 0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) {
        imageStore(uOut, px, vec4(texelFetch(uPicture, px, 0).rgb, 1.0));
        return false;
    }
    n = normalize(n);
    vec4 w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    p = w.xyz / w.w;
    return true;
}
)";

const char* kVoxelView = R"(
uniform sampler3D uVoxAlbedo;
// The voxel that holds the surface, by the side that faces as it does: at the surface, or half a voxel in or out.
bool voxelOf(vec3 p, vec3 n, out int k, out ivec3 c, out int side) {
    vec3 a    = abs(n);
    int  axis = a.x >= a.y && a.x >= a.z ? 0 : (a.y >= a.z ? 1 : 2);
    side = 2 * axis + (n[axis] > 0.0 ? 1 : 0);
    k    = voxLevelAt(p);
    for (int i = 0; i < 3 && k >= 0; ++i) {
        float off = i == 0 ? 0.0 : (i == 1 ? -0.5 : 0.5);
        c = ivec3(floor((p + n * (off * uVoxLevel[k].w) - uVoxLevel[k].xyz) / uVoxLevel[k].w));
        if ((texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r & (1u << uint(side))) != 0u) return true;
    }
    return false;
}
vec3 unevenness(int k, ivec3 own, int side) {
    int   u = (side / 2 + 1) % 3, w = (side / 2 + 2) % 3;
    float sum = 0.0, some = 0.0;
    for (int i = 0; i < 9; ++i) {
        if (i == 4) continue;
        ivec3 B = own;
        B[u] += i % 3 - 1, B[w] += i / 3 - 1;
        vec4 v = voxBlock(k, B, side);
        if (v.a != 0.0) sum += spLum(v.rgb), some += 1.0;
    }
    if (some < 1.0) return vec3(0.0);
    float by = clamp(log2(max(spLum(voxBlock(k, own, side).rgb), 1e-7) / max(sum / some, 1e-7)), -1.0, 1.0);
    return by > 0.0 ? vec3(by, 0.0, 0.0) : vec3(0.0, -0.4 * by, -by);
}
void asRaysSee(ivec2 px) {
    vec2 at   = (vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0;
    vec4 from = uInvViewProj * vec4(at, -1.0, 1.0), to = uInvViewProj * vec4(at, 0.9, 1.0);
    vec3 o    = from.xyz / from.w, d = normalize(to.xyz / to.w - o);
    int   k;
    ivec3 c;
    float t;
    voxBack    = false;
    bool met   = voxMarchNear(o, d, 1.0e6, 0.0, 200.0, k, c, t) && k >= 0;
    vec3 shown = texelFetch(uPicture, px, 0).rgb;
    if (uView == 32 && met) shown = voxRadiance(k, c, d);
    if (uView == 33) {
        shown = vec3(0.0);
        if (met && voxMet >= 0) shown[voxMet / 2] = ((c.x ^ c.y ^ c.z) & 1) == 1 ? 1.0 : 0.6;
        if (voxBack) shown = vec3(1.0, 0.0, 1.0);
    }
    imageStore(uOut, px, vec4(shown, 1.0));
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    vec3  p, n;
    if (any(greaterThanEqual(px, uScreen))) return;
    if (uView >= 32) { asRaysSee(px); return; }
    if (!surfaceAt(px, p, n)) return;
    int   k, side;
    ivec3 c;
    if (!voxelOf(p, n, k, c, side)) { imageStore(uOut, px, vec4(0.05, 0.0, 0.05, 1.0)); return; }
    float s      = uVoxLevel[k].w;
    vec3  centre = uVoxLevel[k].xyz + (vec3(c) + 0.5) * s, shown = vec3(0.0);
    ivec3 own    = ivec3(floor(centre / (2.0 * s)));
    vec4  block  = voxBlock(k, own, side);
    if (uView == 21) shown = voxBounce(k, c, centre, side);
    else if (uView == 22) shown = block.rgb * uBounceScale[k];
    else if (uView == 23) shown = voxSide(k, c, side) / max(texelFetch(uVoxAlbedo, ivec3(c.x + side * uVoxRes, c.y, c.z + k * uVoxRes), 0).rgb, vec3(0.02));
    else if (uView == 24) shown = block.a == 0.0 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, min(abs(block.a) / 16.0, 1.0), block.a < 0.0 ? 1.0 : 0.0);
    else shown = unevenness(k, own, side);
    imageStore(uOut, px, vec4(shown, 1.0));
}
)";

const char* kCascadeView = R"(
uniform sampler2D uBlocks;  // the cascade shown, or the first with its history
uniform ivec2 uShift;
uniform int   uTilePixels, uCascade;
const vec3 kOther = vec3(0.05, 0.0, 0.05);
// What block b holds for a surface facing n, by the cosine; share: how much of the half sphere has light in it; kept:
// the frames of it.
vec3 blockLight(ivec2 b, int c, vec3 n, out float share, out float kept) {
    int   across = 4 << c;
    vec3  sum    = vec3(0.0);
    float some = 0.0, all1 = 0.0, frames = 0.0;
    for (int i = 0; i < across * across; ++i) {
        ivec2 t = ivec2(i % across, i / across);
        float w = max(dot(octDir((vec2(t) + 0.5) / float(across)), n), 0.0);
        if (w <= 0.0) continue;
        vec4 l = texelFetch(uBlocks, b * across + t, 0);
        all1 += w;
        // (a cascade's direction all of whose rays met something before it began holds their light, marked 0.004: not its own)
        if (l.a > (uView <= 28 ? 0.01 : 0.0)) sum += l.rgb * w, some += w, frames += l.a * w;
    }
    share = some / max(all1, 1e-6), kept = frames / max(some, 1e-6);
    return sum / max(some, 1e-6);
}
// Whether the first cascade has a block for the probe (as the resolve looks for one).
bool answered(ivec2 probe) {
    vec4  me   = texelFetch(uProbePos, probe, 0);
    vec3  n    = texelFetch(uProbeNormal, probe, 0).xyz;
    ivec2 base = (probe - 1) >> 1;
    float sum  = 0.0;
    for (int i = 0; i < 4; ++i) {
        uint s = texelFetch(uStands, standAt(1, clamp(base + ivec2(i & 1, i >> 1), ivec2(0), uGrid / 2 - 1)), 0).r;
        if (s != kNone) sum += splitSame(me.xyz, n, texelFetch(uProbePos, ivec2(int(s & 0xFFFFu), int(s >> 16u)), 0).xyz, splitEnds(0, me.w));
    }
    return sum > 1e-3;
}
vec3 fromHowFar(ivec2 probe, vec3 n) {
    float ahead = texelFetch(uProbePos, probe, 0).w;
    vec3  of    = vec3(0.0);
    for (int i = 0; i < 64; ++i) {
        ivec2 cell = ivec2(i & 7, i >> 3);
        vec4  r    = texelFetch(uRaysIn, probe * 8 + cell, 0);
        if (r.a <= 0.0 || splitStopped(r.a)) continue;
        int c = splitCascade(r.a, ahead);
        of[c == 0 ? 0 : (c < 3 ? 1 : 2)] += spLum(r.rgb) * max(dot(octDir((vec2(cell) + 0.5) / 8.0), n), 0.0);
    }
    return of / max(of.r + of.g + of.b, 1e-7);
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    vec3  p, n;
    if (any(greaterThanEqual(px, uScreen)) || !surfaceAt(px, p, n)) return;
    ivec2 probe = clamp((px - uShift + uTilePixels / 2) / uTilePixels, ivec2(0), uGrid - 1), b = probe >> uCascade;
    vec3  shown = kOther;
    if (uView == 31) shown = fromHowFar(probe, n);
    else {
        uint stand = texelFetch(uStands, standAt(uCascade, b), 0).r;
        if (stand != kNone) {
            vec4  at = texelFetch(uProbePos, ivec2(int(stand & 0xFFFFu), int(stand >> 16u)), 0);
            float share, kept;
            vec3  light = blockLight(b, uCascade, n, share, kept);
            if (uView == 30) shown = vec3(answered(probe) ? 0.0 : 1.0, share, clamp(kept / 32.0, 0.0, 1.0));
            else if (splitSame(p, n, at.xyz, splitEnds(uCascade - 1, at.w)) > 0.05) shown = light;
        } else if (uView == 30) shown = vec3(1.0, 0.0, 0.0);
    }
    imageStore(uOut, px, vec4(shown, 1.0));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[stage views] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("stage views: ") + name);
    return shader;
}

void Bind2D(ComputeShader& shader, const char* name, int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
    shader.SetInt(name, unit);
}

int CascadeOf(int view) {
    if (view == StageViews::kCascade3) return 3;
    return view == StageViews::kCascade2 ? 2 : 1;
}

}  // namespace

bool StageViews::Draw(int view, const Inputs& in, const std::string& common, const VoxelLighting* voxels, const SplitCascades* cascades) {
    const bool ofVoxels = OfVoxels(view);
    if (ofVoxels ? !voxels || !voxels->Ready() : !cascades || !cascades->Blocks(1)) return false;
    auto& made = ofVoxels ? voxelView_ : cascadeView_;
    if (!made)
        made = ofVoxels ? Make(std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl() + VoxelLighting::BounceGlsl() + common + kSurfaceGlsl + kVoxelView, "voxels")
                        : Make(common + SplitCascades::BlocksGlsl() + kSurfaceGlsl + kCascadeView, "cascades");
    if (!made) return false;
    ComputeShader& shader = *made;
    shader.Bind();
    if (ofVoxels) {
        voxels->Bind(shader, 6), voxels->BindNear(shader, 8), voxels->BindBounce(shader, 9);
        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_3D, voxels->AlbedoTexture());
        shader.SetInt("uVoxAlbedo", 10);
    } else {
        cascades->BindBlocks(shader, 6);
        Bind2D(shader, "uBlocks", 10, view == kCascade1Kept || view == kCoverage ? cascades->Kept() : cascades->Blocks(CascadeOf(view)));
        shader.SetInt("uCascade", CascadeOf(view));
    }
    Bind2D(shader, "uDepth", 0, in.Depth), Bind2D(shader, "uNormal", 1, in.Normal), Bind2D(shader, "uPicture", 2, in.Picture);
    shader.SetInt("uView", view);
    shader.SetMat4("uInvViewProj", in.InvViewProj);
    glUniform2i(glGetUniformLocation(shader.GetID(), "uScreen"), in.Width, in.Height);
    glBindImageTexture(0, in.Out, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    shader.Dispatch((in.Width + 7) / 8, (in.Height + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE0);
    return true;
}

}  // namespace se::gi
