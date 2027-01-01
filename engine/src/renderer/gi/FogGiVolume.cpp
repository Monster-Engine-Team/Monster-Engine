#include "engine/renderer/gi/FogGiVolume.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/RadianceCache.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

const char* kCommon = R"(
uniform mat4  uInvViewProj, uViewProj;
uniform vec3  uEye, uAhead;
uniform ivec3 uGrid;
uniform vec2  uRange;  // near, far (m ahead of the eye)
uniform vec2  uProj;   // the projection's [2][2] and [3][2]
uniform uint  uFrame;
const float kPi = 3.14159265;
vec3 octDir(vec2 uv) {
    uv = uv * 2.0 - 1.0;
    vec2  a   = abs(uv);
    float dd  = 1.0 - (a.x + a.y);
    float r   = 1.0 - abs(dd);
    float phi = r == 0.0 ? 0.0 : (kPi / 4.0) * ((a.y - a.x) / r + 1.0);
    float f   = r * sqrt(max(2.0 - r * r, 0.0));
    return normalize(vec3(f * sign(uv.x) * abs(cos(phi)), f * sign(uv.y) * abs(sin(phi)), sign(dd) * (1.0 - r * r)));
}
uint pcg(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
float aheadOfSlice(float z) { return uRange.x * pow(uRange.y / uRange.x, z / float(uGrid.z)); }
float sliceOfAhead(float ahead) { return log(max(ahead, 1e-4) / uRange.x) / log(uRange.y / uRange.x) * float(uGrid.z); }
// A cell's point: `at` in cells (its centre: + 0.5).
vec3 cellPoint(vec3 at) {
    vec4 far = uInvViewProj * vec4(at.xy / vec2(uGrid.xy) * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(far.xyz / far.w - uEye);
    return uEye + dir * (aheadOfSlice(at.z) / max(dot(dir, uAhead), 1e-4));
}
)";

// 0. The furthest the screen shows in each cell's square of it (m ahead; Lumen reads its HZB). A
// group a cell, its 64 threads each over a share of the square, then the largest of theirs (one
// thread a cell read all 1024 pixels of it in turn: a few waves for the whole GPU).
const char* kFar = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r32f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth;
uniform ivec2 uScreen;
uniform int   uCell;
shared float sFar[64];
void main() {
    ivec2 c = ivec2(gl_WorkGroupID.xy);
    ivec2 l = ivec2(gl_LocalInvocationID.xy);
    float far = 0.0;
    for (int j = l.y; j < uCell; j += 8)
        for (int i = l.x; i < uCell; i += 8) {
            ivec2 px = c * uCell + ivec2(i, j);
            if (any(greaterThanEqual(px, uScreen))) continue;
            float d = texelFetch(uDepth, px, 0).r;
            far = max(far, d >= 0.99999 ? 1e9 : uProj.y / (d * 2.0 - 1.0 + uProj.x));
        }
    uint k = gl_LocalInvocationIndex;
    sFar[k] = far;
    barrier();
    for (uint n = 32u; n > 0u; n >>= 1u) {
        if (k < n) sFar[k] = max(sFar[k], sFar[k + n]);
        barrier();
    }
    if (k == 0u && all(lessThan(c, uGrid.xy))) imageStore(uOut, c, vec4(sFar[0]));
}
)";

// 1. Each cell's point this frame, and whether the cell is seen: laid out x, y + z * the grid's
// height, for the radiance cache to mark its probes by.
const char* kPlace = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uFarthest;
uniform vec3  uJitter;
uniform float uDepthOffset, uDepthOffsetReach;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (at.x >= uGrid.x || at.y >= uGrid.y * uGrid.z) return;
    ivec3 c = ivec3(at.x, at.y % uGrid.y, at.y / uGrid.y);
    // (seen: its nearer face, a slice nearer for what is read between two slices, is in front of the
    // furthest the screen shows there)
    bool seen = aheadOfSlice(max(float(c.z) - 1.0, 0.0)) < texelFetch(uFarthest, c.xy, 0).r;
    vec3 j = uJitter;
    if (uDepthOffset >= 0.0) {
        vec4  clip = uViewProj * vec4(cellPoint(vec3(c) + j), 1.0);
        float d    = textureLod(uDepth, clip.xy / clip.w * 0.5 + 0.5, 0.0).r;
        float behind = sliceOfAhead(d >= 0.99999 ? 1e9 : uProj.y / (d * 2.0 - 1.0 + uProj.x)) - uDepthOffset - (float(c.z) + j.z);
        if (behind < 0.0 && -behind < uDepthOffsetReach) j.z += behind;
    }
    imageStore(uOut, at, vec4(cellPoint(vec3(c) + j), seen ? 1.0 : 0.0));
}
)";

// 2. The rays: x, y of the output a cell's 3 x 3 texels.
const char* kTrace = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image3D uOut;
uniform sampler2D   uPos;
uniform samplerCube uSky;
uniform int   uHasSky;
uniform float uSkyLod, uSkyScale, uMaxRay, uMaxDistance;
void main() {
    ivec3 id = ivec3(gl_GlobalInvocationID);
    ivec3 c  = ivec3(id.xy / 3, id.z);
    if (any(greaterThanEqual(c, uGrid))) return;
    ivec2 t  = id.xy - c.xy * 3;
    vec4  pp = texelFetch(uPos, ivec2(c.x, c.y + c.z * uGrid.y), 0);
    // A skipped ray has neither radiance nor coverage data. Zero is a valid
    // sample, so use negative coverage to keep it out of all three filters.
    if (pp.w <= 0.0) { imageStore(uOut, id, vec4(0.0, 0.0, 0.0, -1.0)); return; }
    // (where in its texel the ray goes: one of 8 places in turn, the set scrambled by the cell's column)
    uint  i = uFrame % 8u;
    uint  h = pcg(uint(c.x) + pcg(uint(c.y)));
    vec2  e = vec2(fract(float(i) / 8.0 + float(h & 0xFFFFu) / 65536.0), float((bitfieldReverse(i) >> 16u) ^ (h >> 16u)) / 65536.0);
    vec3  d = octDir((vec2(t) + e) / 3.0);
    vec3  light, cached = vec3(0.0);
    float reach = uMaxDistance;
    bool  cache = false;
#ifdef SE_FOG_CACHE
    cache = rcSample(pp.xyz, d, rcSeen(ivec2(c.x, c.y + c.z * uGrid.y)), cached, reach);
#endif
    int   lv;
    ivec3 cell;
    float th;
    // (each ray a ninth of the sphere: its cone's half angle has a cosine of 1 - 2 / 9)
    bool blocked = voxMarch(pp.xyz, d, 0.0, cache ? min(reach, uMaxDistance) : uMaxDistance, lv, cell, th);
    if (blocked) light = voxRadianceCone(lv, cell, pp.xyz + d * (th + 0.05 * voxSize(lv)), d, 0.808 * th);
    else if (cache) light = cached;
    else light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
    float top = max(max(light.r, light.g), light.b);
    if (top > uMaxRay) light *= uMaxRay / top;
    // The rays sample the whole sphere uniformly. Twice the share hitting geometry
    // above the cell estimates how much of its upper hemisphere is blocked.
    imageStore(uOut, id, vec4(max(light, vec3(0.0)), blocked && d.y > 0.0 ? 2.0 : 0.0));
}
)";

// 3. Each ray with the same ray of the cells either side along one axis.
const char* kFilter = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image3D uOut;
uniform sampler3D uIn;
uniform ivec3 uAxis;
uniform int   uSamples;
uniform float uDeviation;
void main() {
    ivec3 id = ivec3(gl_GlobalInvocationID);
    ivec3 c  = ivec3(id.xy / 3, id.z);
    if (any(greaterThanEqual(c, uGrid))) return;
    vec4 centre = texelFetch(uIn, id, 0);
    if (centre.a < 0.0) { imageStore(uOut, id, centre); return; }
    ivec2 t   = id.xy - c.xy * 3;
    vec4  sum = centre;
    float all = 1.0;
    for (int o = -uSamples; o <= uSamples; ++o) {
        ivec3 n = c + uAxis * o;
        if (any(lessThan(n, ivec3(0))) || any(greaterThanEqual(n, uGrid))) continue;
        if (o == 0) continue;
        vec4 ray = texelFetch(uIn, ivec3(n.xy * 3 + t, n.z), 0);
        if (ray.a < 0.0) continue;
        float w = exp(-float(o * o) / (2.0 * uDeviation * uDeviation));
        sum += ray * w;
        all += w;
    }
    imageStore(uOut, id, sum / all);
}
)";

// 4. A cell's rays as two bands of spherical harmonics (Unreal's basis: 0.282095, -0.488603 y,
// 0.488603 z, -0.488603 x), each ray at its texel's mean direction, times pi / 9; then mixed with what the
// cell's place held last frame (its centre, through last frame's matrix): uKeep of the history, all
// of it where the cell is not seen now, none where its place was outside the grid (Lumen's
// TranslucencyGIVolumeHistory; the directional band kept as one number a coefficient, weighed over the
// colours by their luminance, and given back its colour by the ambient band's).
const char* kIntegrate = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rgba16f, binding = 0) uniform writeonly image3D uAmbient;
layout(rgba16f, binding = 1) uniform writeonly image3D uDirectional;
uniform sampler3D uRays, uWasAmbient, uWasDirectional;
uniform sampler2D uPos;
uniform mat4  uPrevViewProj;
uniform int   uHasHistory;
uniform float uKeep, uHistoryScale;
const vec3 kLuma = vec3(0.3, 0.59, 0.11);
void main() {
    ivec3 c = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, uGrid))) return;
    float cover = 0.0;
    vec3 band0 = vec3(0.0), by = vec3(0.0), bz = vec3(0.0), bx = vec3(0.0);
    bool seen  = texelFetch(uPos, ivec2(c.x, c.y + c.z * uGrid.y), 0).w > 0.0;
    if (seen) {
        for (int t = 0; t < 9; ++t) {
            vec4 ray = texelFetch(uRays, ivec3(c.xy * 3 + ivec2(t % 3, t / 3), c.z), 0);
            vec3 l = ray.rgb;
            cover += ray.a * (1.0 / 9.0);
            // First moments of the equal-area octahedral map over its nine
            // texels. The centre directions alone bias uniform light towards +Z.
            vec2 cell = vec2(t % 3 - 1, t / 3 - 1);
            int ring = int(dot(cell, cell));
            const vec3 xy = vec3(0.0, 0.842261, 0.506615);
            const vec3 z = vec3(0.87037037, 0.26851852, -0.48611111);
            vec3 d = vec3(cell * xy[ring], z[ring]);
            band0 += l * 0.282095, by += l * (-0.488603 * d.y), bz += l * (0.488603 * d.z), bx += l * (-0.488603 * d.x);
        }
        band0 *= kPi / 9.0, by *= kPi / 9.0, bz *= kPi / 9.0, bx *= kPi / 9.0;
    }
    if (uHasHistory == 1) {
        vec4 was = uPrevViewProj * vec4(cellPoint(vec3(c) + 0.5), 1.0);
        vec3 at  = was.w > 0.0 ? vec3(was.xy / was.w * 0.5 + 0.5, sliceOfAhead(was.w) / float(uGrid.z)) : vec3(-1.0);
        if (all(greaterThanEqual(at, vec3(0.0))) && all(lessThan(at, vec3(1.0)))) {
            vec4 old = textureLod(uWasAmbient, at, 0.0);
            vec3 a = old.rgb * uHistoryScale;
            vec3 d = textureLod(uWasDirectional, at, 0.0).rgb * uHistoryScale;
            if (!any(isnan(a)) && !any(isinf(a)) && !any(isnan(d)) && !any(isinf(d))) {
                vec3  tint = a / (dot(a, kLuma) + 1e-5);
                float keep = seen ? uKeep : 1.0;
                if (!isnan(old.a) && !isinf(old.a)) cover = mix(cover, old.a, keep);
                band0 = mix(band0, a, keep), by = mix(by, d.x * tint, keep), bz = mix(bz, d.y * tint, keep), bx = mix(bx, d.z * tint, keep);
            }
        }
    }
    imageStore(uAmbient, c, vec4(band0, cover));
    imageStore(uDirectional, c, vec4(dot(by, kLuma), dot(bz, kLuma), dot(bx, kLuma), 0.0));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[fog gi] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("fog gi: ") + name);
    return shader;
}

uint32_t Make2D(GLenum format, int w, int h) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

uint32_t Make3D(int w, int h, int d, GLenum filter) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, w, h, d);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    return tex;
}

float Halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    for (uint32_t i = index; i > 0; i /= base) f /= static_cast<float>(base), r += f * static_cast<float>(i % base);
    return r;
}

void Bind2D(int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
}

void Bind3D(int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, tex);
}

}  // namespace

FogGiVolume::FogGiVolume() = default;
FogGiVolume::~FogGiVolume() { Shutdown(); }

void FogGiVolume::Shutdown() {
    for (uint32_t* t : {&farthest_, &pos_, &rays_[0], &rays_[1], &gi0_[0], &gi0_[1], &gi1_[0], &gi1_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    far_.reset(), place_.reset(), trace_.reset(), traceDirect_.reset(), filter_.reset(), integrate_.reset();
    cache_.reset();
    gx_ = gy_ = gz_ = 0;
}

void FogGiVolume::Reset() {
    if (cache_) cache_->Reset();
    valid_ = false;
}

bool FogGiVolume::Init() {
    const std::string common = kCommon, vox = VoxelLighting::TraceGlsl();
    far_         = Make(common + kFar, "furthest depth");
    place_       = Make(common + kPlace, "cells");
    trace_       = Make("#define SE_FOG_CACHE\n" + vox + RadianceCache::SampleGlsl() + common + kTrace, "rays");
    traceDirect_ = Make(vox + common + kTrace, "rays without the cache");
    filter_      = Make(common + kFilter, "filter");
    integrate_   = Make(common + kIntegrate, "harmonics");
    return far_ && place_ && trace_ && traceDirect_ && filter_ && integrate_;
}

void FogGiVolume::Common(ComputeShader& s) const {
    const glm::mat4 viewProj = in_.Projection * in_.View, inverse = glm::inverse(in_.View);
    s.Bind();
    s.SetMat4("uInvViewProj", glm::inverse(viewProj));
    s.SetMat4("uViewProj", viewProj);
    s.SetVec3("uEye", glm::vec3(inverse[3]));
    s.SetVec3("uAhead", -glm::normalize(glm::vec3(inverse[2])));
    s.SetVec2("uRange", glm::vec2(config_.Near, config_.Far));
    s.SetVec2("uProj", glm::vec2(in_.Projection[2][2], in_.Projection[3][2]));
    glUniform3i(glGetUniformLocation(s.GetID(), "uGrid"), gx_, gy_, gz_);
    glUniform1ui(glGetUniformLocation(s.GetID(), "uFrame"), frame_);
}

bool FogGiVolume::Begin(const FogGiFrame& in, const VoxelLighting& voxels) {
    begun_ = false;
    const int      width = in.Width, height = in.Height;
    const uint32_t depth = in.Depth;
    if (failed_ || width <= 0 || height <= 0 || !depth || !voxels.Ready()) return false;
    if (!far_ && !Init()) {
        SE_LOG_ERROR("[fog gi] the fog keeps its one ambient colour");
        failed_ = true;
        return false;
    }
    const int cell = std::max(8, config_.CellPixels);
    const int gx = (width + cell - 1) / cell, gy = (height + cell - 1) / cell, gz = std::max(4, config_.Slices / 4 * 4);
    if (gx != gx_ || gy != gy_ || gz != gz_) {
        for (uint32_t* t : {&farthest_, &pos_, &rays_[0], &rays_[1], &gi0_[0], &gi0_[1], &gi1_[0], &gi1_[1]})
            if (*t) glDeleteTextures(1, t), *t = 0;
        farthest_ = Make2D(GL_R32F, gx, gy);
        pos_      = Make2D(GL_RGBA32F, gx, gy * gz);
        for (uint32_t& r : rays_) r = Make3D(gx * 3, gy * 3, gz, GL_NEAREST);
        for (int i = 0; i < 2; ++i) gi0_[i] = Make3D(gx, gy, gz, GL_LINEAR), gi1_[i] = Make3D(gx, gy, gz, GL_LINEAR);
        valid_ = false;
        glBindTexture(GL_TEXTURE_3D, 0);
        gx_ = gx, gy_ = gy, gz_ = gz;
        if (cache_) cache_->Reset();
    }
    ++frame_;
    in_ = in;
    const glm::vec3  eye = glm::vec3(glm::inverse(in.View)[3]);
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
    Common(*far_);
    glBindImageTexture(0, farthest_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    Bind2D(0, depth);
    far_->SetInt("uDepth", 0);
    far_->SetInt("uCell", cell);
    glUniform2i(glGetUniformLocation(far_->GetID(), "uScreen"), width, height);
    far_->Dispatch(static_cast<uint32_t>(gx), static_cast<uint32_t>(gy), 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("fog: farthest");

    Common(*place_);
    glBindImageTexture(0, pos_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    Bind2D(0, depth), Bind2D(1, farthest_);
    place_->SetInt("uDepth", 0), place_->SetInt("uFarthest", 1);
    place_->SetVec3("uJitter", glm::vec3(Halton(frame_ & 1023u, 2), Halton(frame_ & 1023u, 3), Halton(frame_ & 1023u, 5)));
    place_->SetFloat("uDepthOffset", config_.DepthOffset);
    place_->SetFloat("uDepthOffsetReach", config_.DepthOffsetReach);
    place_->Dispatch(static_cast<uint32_t>((gx + 7) / 8), static_cast<uint32_t>((gy * gz + 7) / 8), 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("fog: place");

    // The volume's own radiance cache (r.Lumen.TranslucencyVolume.RadianceCache.*: clipmaps of 24^3
    // cells, the first 25 m each way, as many as reach Far; probes of 8 x 8 texels; 100 traced a frame).
    // (SE_FOG_GI_CACHE=1: the cells' rays go on in probes of the world's, for checks.)
    static const bool asked = [] { const char* v = std::getenv("SE_FOG_GI_CACHE"); return v && v[0] == '1'; }();
    config_.RadianceCache   = config_.RadianceCache || asked;
    const bool cached       = config_.RadianceCache;
    if (cached) {
        if (!cache_) {
            cache_ = std::make_unique<RadianceCache>();
            RadianceCacheConfig& c = cache_->Config();
            c.GridResolution  = 24;
            c.FirstExtent     = 25.0f;
            c.ProbeResolution = 8;
            c.TraceBudget     = 100;
            c.Clipmaps        = std::clamp(1 + static_cast<int>(std::ceil(std::log2(std::max(config_.Far / c.FirstExtent, 1.0f)))), 1, 4);
        }
        cache_->Marks = Marks;
        cacheChosen_ = cache_->Choose(pos_, 0, gx, gy * gz, eye, voxels);
    }
    if (Marks) Marks->Mark("fog: radiance cache");
    begun_ = true;
    return true;
}

void FogGiVolume::TraceCache(const VoxelLighting& voxels) {
    if (begun_ && cacheChosen_) cache_->Trace(voxels, in_.Sky, in_.SkyLod, in_.SkyScale);
    cacheChosen_ = false;
}

bool FogGiVolume::Finish(const VoxelLighting& voxels) {
    if (!begun_) return false;
    begun_ = false;
    const int        gx = gx_, gy = gy_, gz = gz_;
    const bool       cached = config_.RadianceCache;
    const GLbitfield wrote  = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
    glMemoryBarrier(wrote);
    ComputeShader& trace = cached ? *trace_ : *traceDirect_;
    Common(trace);
    voxels.Bind(trace, 6);
    if (cached) cache_->Bind(trace, 8);
    glBindImageTexture(0, rays_[0], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, pos_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, in_.Sky);
    trace.SetInt("uPos", 0), trace.SetInt("uSky", 1);
    trace.SetInt("uHasSky", in_.Sky ? 1 : 0);
    trace.SetFloat("uSkyLod", in_.SkyLod);
    trace.SetFloat("uSkyScale", in_.SkyScale);
    trace.SetFloat("uMaxRay", config_.MaxRayIntensity);
    trace.SetFloat("uMaxDistance", config_.MaxDistance);
    trace.Dispatch(static_cast<uint32_t>((gx * 3 + 7) / 8), static_cast<uint32_t>((gy * 3 + 7) / 8), static_cast<uint32_t>(gz));
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("fog: trace");

    int from = 0;
    if (config_.SpatialFilter) {
        Common(*filter_);
        filter_->SetInt("uIn", 0);
        filter_->SetInt("uSamples", std::clamp(config_.SpatialSamples, 1, 8));
        filter_->SetFloat("uDeviation", std::max(config_.SpatialDeviation, 0.01f));
        for (int axis = 0; axis < 3; ++axis) {
            glUniform3i(glGetUniformLocation(filter_->GetID(), "uAxis"), axis == 0, axis == 1, axis == 2);
            glBindImageTexture(0, rays_[1 - from], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
            Bind3D(0, rays_[from]);
            filter_->Dispatch(static_cast<uint32_t>((gx * 3 + 7) / 8), static_cast<uint32_t>((gy * 3 + 7) / 8), static_cast<uint32_t>(gz));
            glMemoryBarrier(wrote);
            from = 1 - from;
        }
    }
    if (Marks) Marks->Mark("fog: filter");

    const int prev = cur_;
    cur_           = 1 - cur_;
    Common(*integrate_);
    glBindImageTexture(0, gi0_[cur_], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, gi1_[cur_], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind3D(0, rays_[from]), Bind2D(1, pos_), Bind3D(2, gi0_[prev]), Bind3D(3, gi1_[prev]);
    integrate_->SetInt("uRays", 0), integrate_->SetInt("uPos", 1), integrate_->SetInt("uWasAmbient", 2), integrate_->SetInt("uWasDirectional", 3);
    integrate_->SetMat4("uPrevViewProj", wasViewProj_);
    integrate_->SetInt("uHasHistory", valid_ ? 1 : 0);
    integrate_->SetFloat("uKeep", std::clamp(config_.HistoryWeight, 0.0f, 0.99f));
    integrate_->SetFloat("uHistoryScale", in_.HistoryScale);
    integrate_->Dispatch(static_cast<uint32_t>((gx + 3) / 4), static_cast<uint32_t>((gy + 3) / 4), static_cast<uint32_t>(gz / 4));
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("fog: integrate");
    glActiveTexture(GL_TEXTURE0);
    viewProj_ = wasViewProj_ = in_.Projection * in_.View;
    valid_    = true;
    return true;
}

}  // namespace se::gi
