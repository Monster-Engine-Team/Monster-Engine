#include "engine/renderer/gi/RadianceCache.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

// What the passes and the readers share. A grid cell is held at its coordinates modulo the grid (the
// grids move with the eye without copying): the indirection at that place holds its probe + 1 (0:
// none, kTaken: being given one), and the probe its cell, to tell it from the cell a grid's width off.
const char* kShared = R"(
#define kTaken 0xFFFFFFFFu
uniform int   uRcGrid, uRcClipmaps, uRcRes, uRcSide;
uniform ivec4 uRcCorner[4];  // xyz: each grid's lowest cell; w unused
uniform vec4  uRcCell;       // the first grid's cell size (m), the others twice each
struct RcProbe { ivec4 cell; uvec4 state; };  // cell w: its grid (-1: free); state x: last needed, y: last traced (0: never)
layout(std430, binding = 4) buffer RcIndirect { uint rcIndirect[]; };
layout(std430, binding = 5) buffer RcProbes { RcProbe rcProbes[]; };
float rcCell(int c) { return uRcCell.x * exp2(float(c)); }
uint rcSlot(ivec3 a, int c) {
    ivec3 m = ((a % uRcGrid) + uRcGrid) % uRcGrid;
    return uint(c * uRcGrid * uRcGrid * uRcGrid + (m.z * uRcGrid + m.y) * uRcGrid + m.x);
}
// The finest grid that holds p with all eight probes round it inside (-1: none), p in its cells.
int rcClipmap(vec3 p, out vec3 g) {
    for (int c = 0; c < uRcClipmaps; ++c) {
        g = p / rcCell(c) - vec3(uRcCorner[c].xyz);
        if (all(greaterThan(g, vec3(0.5))) && all(lessThan(g, vec3(float(uRcGrid) - 0.5)))) return c;
    }
    return -1;
}
)";

// The inverse of the equal-area octahedral map (octDir), and a texel's neighbour across the map's
// edges (Lumen's OctahedralMapWrapBorder, for a map of n).
const char* kOct = R"(
vec2 rcOctUV(vec3 d) {
    vec3  a   = abs(d);
    float r   = sqrt(max(1.0 - a.z, 0.0));
    float phi = atan(a.y, max(a.x, 1e-20)) * (2.0 / 3.14159265);
    float diff = r * (2.0 * phi - 1.0);
    float sum  = d.z >= 0.0 ? r : 2.0 - r;
    vec2  uv   = vec2(sum - diff, sum + diff) * 0.5;
    uv *= vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return uv * 0.5 + 0.5;
}
ivec2 rcWrap(ivec2 q, int n) {
    q += 1;
    if (q.x < 1) { q.x = 1 - q.x; q.y = n + 1 - q.y; }
    if (q.x >= n + 1) { q.x = n + 1 - (q.x - n); q.y = n + 1 - q.y; }
    if (q.y < 1) { q.y = 1 - q.y; q.x = n + 1 - q.x; }
    if (q.y >= n + 1) { q.y = n + 1 - (q.y - n); q.x = n + 1 - q.x; }
    return clamp(q - 1, ivec2(0), ivec2(n - 1));
}
)";

const char* kSample = R"(
uniform sampler2D uRcAtlasMap;
uniform int uRcAcross;
layout(std430, binding = 7) readonly buffer RcSeen { uint rcSeenBits[]; };
// Which of the eight probes round a screen probe it sees (kMark).
uint rcSeen(ivec2 sp) { return rcSeenBits[sp.y * uRcAcross + sp.x]; }
// A probe's light along d, and how much of it there is (a: 0 to 1): a texel whose ray met something
// nearer than TMin has none, for what it saw is not what a ray from beside it sees past that.
vec4 rcProbeLight(uint q, vec3 d) {
    ivec2 tile = ivec2(int(q) % uRcSide, int(q) / uRcSide) * uRcRes;
    vec2  f    = rcOctUV(d) * float(uRcRes) - 0.5;
    ivec2 b    = ivec2(floor(f));
    vec2  w    = f - vec2(b);
    vec4  sum  = vec4(0.0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o   = ivec2(k & 1, k >> 1);
        vec4  tap = texelFetch(uRcAtlasMap, tile + rcWrap(b + o, uRcRes), 0);
        sum += vec4(tap.rgb, 1.0) * (tap.a * (o.x == 1 ? w.x : 1.0 - w.x) * (o.y == 1 ? w.y : 1.0 - w.y));
    }
    return sum;
}
// The light coming to p from d out of the probes round it that it sees (each its own light along d),
// and how far a ray from p must go before it may take it: the probes' TMin and a cell's diagonal more.
// The others stand past a wall, and what they see is not what comes to p. False: none to be had.
bool rcSample(vec3 p, vec3 d, uint seen, out vec3 light, out float reach) {
    light = vec3(0.0);
    reach = 0.0;
    vec3 g;
    int  c = rcClipmap(p, g);
    if (c < 0 || seen == 0u) return false;
    ivec3 lo = ivec3(floor(g - 0.5));
    vec3  f  = g - 0.5 - vec3(lo);
    float all1 = 0.0;
    for (int k = 0; k < 8; ++k) {
        if ((seen & (1u << uint(k))) == 0u) continue;
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
        ivec3 a = uRcCorner[c].xyz + lo + o;
        uint  v = rcIndirect[rcSlot(a, c)];
        if (v == 0u || v == kTaken) return false;
        RcProbe pr = rcProbes[v - 1u];
        if (pr.cell != ivec4(a, c) || pr.state.y == 0u) return false;
        vec3 t = mix(vec3(1.0) - f, f, vec3(o));
        vec4 l = rcProbeLight(v - 1u, d) * (t.x * t.y * t.z);
        light += l.rgb, all1 += l.a;
    }
    if (all1 < 0.05) return false;
    light /= all1;
    reach = 2.0 * rcCell(c) * sqrt(3.0);
    return true;
}
)";

// Clear: no probes, every one free.
const char* kInit = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 6) buffer RcCounters { uint freeCount, traceCount, traceTiles, traceOne, kept, lists[]; };
uniform int uCapacity, uSlots;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i < uint(uSlots)) rcIndirect[i] = 0u;
    if (i < uint(uCapacity)) {
        rcProbes[i].cell  = ivec4(0, 0, 0, -1);
        rcProbes[i].state = uvec4(0u);
        lists[i]          = uint(uCapacity) - 1u - i;
    }
    if (i == 0u) freeCount = uint(uCapacity), traceCount = 0u, kept = 0u;
}
)";

// Each probe no screen probe has needed for KeepFrames, or whose cell its grid has left, set free.
const char* kFree = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 6) buffer RcCounters { uint freeCount, traceCount, traceTiles, traceOne, kept, lists[]; };
uniform int  uCapacity, uKeep;
uniform uint uFrameNo;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= uint(uCapacity)) return;
    RcProbe pr = rcProbes[i];
    if (pr.cell.w < 0) return;
    ivec3 local = pr.cell.xyz - uRcCorner[pr.cell.w].xyz;
    bool  gone  = any(lessThan(local, ivec3(0))) || any(greaterThanEqual(local, ivec3(uRcGrid)));
    if (!gone && pr.state.x + uint(uKeep) >= uFrameNo) { atomicAdd(kept, 1u); return; }
    atomicCompSwap(rcIndirect[rcSlot(pr.cell.xyz, pr.cell.w)], i + 1u, 0u);
    rcProbes[i].cell = ivec4(0, 0, 0, -1);
    lists[atomicAdd(freeCount, 1u)] = i;
}
)";

// The eight probes round each screen probe that it sees (a short ray to each, once for all the rays the
// screen probe sends): kept if they are there, else given a free one.
const char* kMark = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, binding = 6) buffer RcCounters { uint freeCount, traceCount, traceTiles, traceOne, kept, lists[]; };
layout(std430, binding = 7) writeonly buffer RcSeen { uint rcSeenBits[]; };
uniform sampler2D uProbePos, uProbeNormal;
uniform int   uOnSurface;  // the screen probes lie on surfaces, whose normals are given
uniform ivec2 uProbes;
uniform uint  uFrameNo;
bool sees(vec3 a, vec3 b) {
    vec3  d = b - a;
    float l = length(d), th;
    int   lv;
    ivec3 hc;
    voxBack = false;
    return l < 1e-3 || !(voxMarchNear(a, d / l, 1.0e6, 0.0, l, lv, hc, th) || voxBack);
}
void main() {
    ivec2 sp = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(sp, uProbes))) return;
    uint at = uint(sp.y * uProbes.x + sp.x), seen = 0u;
    rcSeenBits[at] = 0u;
    vec4 pp = texelFetch(uProbePos, sp, 0);
    if (pp.w <= 0.0) return;
    vec3 g;
    int  c = rcClipmap(pp.xyz, g);
    if (c < 0) return;
    vec3 from = pp.xyz;
    if (uOnSurface == 1) from += texelFetch(uProbeNormal, sp, 0).xyz * max(0.02, 0.03 * voxSize(max(voxLevelAt(pp.xyz), 0)));
    ivec3 lo = ivec3(floor(g - 0.5));
    for (int k = 0; k < 8; ++k) {
        ivec3 a = uRcCorner[c].xyz + lo + ivec3(k & 1, (k >> 1) & 1, k >> 2);
        if (!sees(from, (vec3(a) + 0.5) * rcCell(c))) continue;
        seen |= 1u << uint(k);
        uint  s = rcSlot(a, c);
        uint  v = rcIndirect[s];
        if (v == kTaken) continue;
        if (v != 0u) {
            if (rcProbes[v - 1u].cell == ivec4(a, c)) rcProbes[v - 1u].state.x = uFrameNo;
            continue;
        }
        if (atomicCompSwap(rcIndirect[s], 0u, kTaken) != 0u) continue;
        uint n = atomicAdd(freeCount, 0xFFFFFFFFu);
        if (n == 0u || n > 0x7FFFFFFFu) {
            atomicAdd(freeCount, 1u);
            rcIndirect[s] = 0u;
            continue;
        }
        uint q = lists[n - 1u];
        rcProbes[q].cell  = ivec4(a, c);
        rcProbes[q].state = uvec4(uFrameNo, 0u, 0u, 0u);
        rcIndirect[s]     = q + 1u;
    }
    rcSeenBits[at] = seen;
}
)";

// The probes to trace this frame: first those never traced (uPhase 0), then the rest in turn, each
// every uEvery frames (1).
const char* kSchedule = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 6) buffer RcCounters { uint freeCount, traceCount, traceTiles, traceOne, kept, lists[]; };
uniform int  uCapacity, uPhase, uEvery;
uniform uint uFrameNo;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= uint(uCapacity)) return;
    RcProbe pr = rcProbes[i];
    if (pr.cell.w < 0 || pr.state.x != uFrameNo) return;
    bool take = uPhase == 0 ? pr.state.y == 0u : (pr.state.y != 0u && (i + uFrameNo) % uint(uEvery) == 0u);
    if (take) lists[uint(uCapacity) + atomicAdd(traceCount, 1u)] = i;
}
)";

// Each probe of the list (one work group, each thread 2 x 2 texels): its rays from TMin out, through
// the voxels (their light over each ray's cone where it meets them), else the sky.
const char* kTrace = R"(
layout(local_size_x = 16, local_size_y = 16) in;
layout(std430, binding = 6) buffer RcCounters { uint freeCount, traceCount, traceTiles, traceOne, kept, lists[]; };
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform samplerCube uSky;
uniform int   uCapacity, uHasSky, uTiles;  // uTiles: tiles of 16 x 16 rays a side of a probe
uniform uint  uFrameNo;
uniform float uSkyLod, uSkyScale, uMaxDistance;
vec3 rcOctDir(vec2 uv) {
    uv = uv * 2.0 - 1.0;
    vec2  a   = abs(uv);
    float dd  = 1.0 - (a.x + a.y);
    float r   = 1.0 - abs(dd);
    float phi = r == 0.0 ? 0.0 : (3.14159265 / 4.0) * ((a.y - a.x) / r + 1.0);
    float f   = r * sqrt(max(2.0 - r * r, 0.0));
    return normalize(vec3(f * sign(uv.x) * abs(cos(phi)), f * sign(uv.y) * abs(sin(phi)), sign(dd) * (1.0 - r * r)));
}
void main() {
    uint n    = gl_WorkGroupID.x;
    uint part = gl_WorkGroupID.y;
    if (n >= traceCount) return;
    uint    q    = lists[uint(uCapacity) + n];
    RcProbe pr   = rcProbes[q];
    float   cell = rcCell(pr.cell.w);
    vec3    o    = (vec3(pr.cell.xyz) + 0.5) * cell;
    float   tMin = cell * sqrt(3.0);
    float   m    = float(uRcRes);
    float   tanHalf = sqrt(max(2.0 * m * m - 1.0, 0.0)) / max(m * m - 1.0, 1e-3);
    ivec2   tile = ivec2(int(q) % uRcSide, int(q) / uRcSide) * uRcRes;
    {
        ivec2 t = ivec2(gl_LocalInvocationID.xy) + ivec2(int(part) % uTiles, int(part) / uTiles) * 16;
        if (any(greaterThanEqual(t, ivec2(uRcRes)))) return;
        vec3  d = rcOctDir((vec2(t) + 0.5) / m);
        vec3  light;
        int   lv;
        ivec3 hc;
        float th;
        // (inside each thing's own edges, as the screen probes' rays: whole voxels made a lamp larger here)
        // (From the probe itself: begun at TMin it began past a wall nearer than that.)
        bool hit = voxMarchNear(o, d, 1.0e6, 0.0, uMaxDistance, lv, hc, th);
        bool valid = !voxBack && (!hit || th >= tMin);
        if (!valid) light = vec3(0.0);
        else if (hit) light = voxRadianceCone(lv, hc, o + d * (th + 0.05 * voxSize(lv)), d, tanHalf * th);
        else light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
        imageStore(uOut, tile + t, vec4(max(light, vec3(0.0)), valid ? 1.0 : 0.0));
    }
    if (part == 0u && gl_LocalInvocationIndex == 0u) rcProbes[q].state.y = uFrameNo;
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[radiance cache] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("radiance cache: ") + name);
    return shader;
}

const std::string& SampleSource() {
    static const std::string s = std::string(kShared) + kOct + kSample;
    return s;
}

}  // namespace

RadianceCache::RadianceCache() = default;
RadianceCache::~RadianceCache() { Shutdown(); }

const char* RadianceCache::SampleGlsl() { return SampleSource().c_str(); }

float RadianceCache::CellSize(int clipmap) const {
    return 2.0f * config_.FirstExtent / static_cast<float>(std::max(1, config_.GridResolution)) * std::exp2(static_cast<float>(clipmap));
}

bool RadianceCache::Init() {
    const std::string shared = kShared;
    init_     = Make(shared + kInit, "clear");
    free_     = Make(shared + kFree, "free");
    mark_     = Make(std::string(VoxelLighting::MarchGlsl()) + VoxelLighting::NearGlsl() + shared + kMark, "mark");
    schedule_ = Make(shared + kSchedule, "schedule");
    trace_    = Make(std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl() + shared + kTrace, "trace");
    ready_    = init_ && free_ && mark_ && schedule_ && trace_;
    return ready_;
}

void RadianceCache::Destroy() {
    for (uint32_t* b : {&indirect_, &probes_, &counters_, &seen_})
        if (*b) glDeleteBuffers(1, b), *b = 0;
    if (atlas_) glDeleteTextures(1, &atlas_), atlas_ = 0;
    capacity_ = grid_ = clipmaps_ = res_ = 0, seenRoom_ = 0;
}

void RadianceCache::Shutdown() {
    Destroy();
    init_.reset(), free_.reset(), mark_.reset(), schedule_.reset(), trace_.reset();
    ready_ = false;
}

void RadianceCache::Bind(ComputeShader& shader, int unit) const {
    shader.SetInt("uRcGrid", grid_);
    shader.SetInt("uRcClipmaps", clipmaps_);
    shader.SetInt("uRcRes", res_);
    shader.SetInt("uRcSide", std::max(1, config_.AtlasProbes));
    shader.SetVec4("uRcCell", glm::vec4(CellSize(0), 0.0f, 0.0f, 0.0f));
    for (int c = 0; c < clipmaps_; ++c)
        glUniform4i(glGetUniformLocation(shader.GetID(), ("uRcCorner[" + std::to_string(c) + "]").c_str()), corner_[c].x, corner_[c].y, corner_[c].z, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, indirect_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, probes_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, seen_);
    shader.SetInt("uRcAcross", across_);
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, atlas_);
    shader.SetInt("uRcAtlasMap", unit);
    glActiveTexture(GL_TEXTURE0);
}

bool RadianceCache::Update(uint32_t probePos, uint32_t probeNormal, int probesX, int probesY, const glm::vec3& eye, const VoxelLighting& voxels, uint32_t sky, float skyLod,
                           float skyScale) {
    if (!Choose(probePos, probeNormal, probesX, probesY, eye, voxels)) return false;
    Trace(voxels, sky, skyLod, skyScale);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (Marks) Marks->Mark("radiance cache: trace");
    return true;
}

bool RadianceCache::Choose(uint32_t probePos, uint32_t probeNormal, int probesX, int probesY, const glm::vec3& eye, const VoxelLighting& voxels) {
    if (!ready_ && !Init()) return false;
    const int atlasSide = std::max(1, config_.AtlasProbes);
    const int capacity  = atlasSide * atlasSide;
    const int grid      = std::max(4, config_.GridResolution);
    const int clipmaps  = std::clamp(config_.Clipmaps, 1, 4);
    const int res       = std::max(4, config_.ProbeResolution);
    if (capacity != capacity_ || grid != grid_ || clipmaps != clipmaps_ || res != res_) {
        Destroy();
        capacity_ = capacity, grid_ = grid, clipmaps_ = clipmaps, res_ = res;
        const size_t slots = static_cast<size_t>(clipmaps) * grid * grid * grid;
        glGenBuffers(1, &indirect_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, indirect_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(slots * sizeof(uint32_t)), nullptr, GL_DYNAMIC_DRAW);
        glGenBuffers(1, &probes_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, probes_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(capacity) * 32, nullptr, GL_DYNAMIC_DRAW);
        glGenBuffers(1, &counters_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, counters_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>((5 + 2 * static_cast<size_t>(capacity)) * sizeof(uint32_t)), nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        glGenTextures(1, &atlas_);
        glBindTexture(GL_TEXTURE_2D, atlas_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, atlasSide * res, atlasSide * res);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        reset_ = true;
    }
    across_ = probesX;
    if (const size_t room = static_cast<size_t>(probesX) * probesY; room > seenRoom_) {
        if (!seen_) glGenBuffers(1, &seen_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, seen_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(room * sizeof(uint32_t)), nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        seenRoom_ = room;
    }
    ++frame_;
    for (int c = 0; c < clipmaps; ++c) corner_[c] = glm::ivec3(glm::floor(eye / CellSize(c))) - glm::ivec3(grid / 2);

    const GLbitfield wrote = GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
    auto bindAll = [this](ComputeShader& s) { BindAll(s); };
    if (reset_) {
        const int slots = clipmaps * grid * grid * grid;
        bindAll(*init_);
        init_->SetInt("uSlots", slots);
        init_->Dispatch(static_cast<uint32_t>((std::max(slots, capacity) + 63) / 64), 1, 1);
        glMemoryBarrier(wrote);
        reset_ = false;
    }
    {
        const uint32_t side    = static_cast<uint32_t>((res + 15) / 16);
        const uint32_t zero[4] = {0, side * side, 1, 0};  // (the trace's work groups: its count, tiles a probe, 1; and the kept count)
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, counters_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof zero, zero);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    }
    bindAll(*free_);
    free_->SetInt("uKeep", std::max(1, config_.KeepFrames));
    free_->Dispatch(static_cast<uint32_t>((capacity + 63) / 64), 1, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("radiance cache: free");

    bindAll(*mark_);
    voxels.BindMarch(*mark_, 8);
    voxels.BindNear(*mark_, 11);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, probeNormal);
    mark_->SetInt("uProbeNormal", 1);
    mark_->SetInt("uOnSurface", probeNormal ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, probePos);
    mark_->SetInt("uProbePos", 0);
    glUniform2i(glGetUniformLocation(mark_->GetID(), "uProbes"), probesX, probesY);
    mark_->Dispatch(static_cast<uint32_t>((probesX + 7) / 8), static_cast<uint32_t>((probesY + 7) / 8), 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("radiance cache: mark");

    bindAll(*schedule_);
    schedule_->SetInt("uEvery", std::max(1, capacity / std::max(1, config_.TraceBudget)));
    for (int phase = 0; phase < 2; ++phase) {
        schedule_->SetInt("uPhase", phase);
        schedule_->Dispatch(static_cast<uint32_t>((capacity + 63) / 64), 1, 1);
        glMemoryBarrier(wrote);
    }
    if (Marks) Marks->Mark("radiance cache: schedule");

    if (count_) {
        uint32_t c[5] = {};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, counters_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof c, c);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        traced_ = c[1], kept_ = c[4];
    }
    return true;
}

void RadianceCache::BindAll(ComputeShader& s) const {
    s.Bind();
    Bind(s, 7);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, counters_);
    s.SetInt("uCapacity", capacity_);
    glUniform1ui(glGetUniformLocation(s.GetID(), "uFrameNo"), frame_);
}

void RadianceCache::Trace(const VoxelLighting& voxels, uint32_t sky, float skyLod, float skyScale) {
    BindAll(*trace_);
    voxels.Bind(*trace_, 8);
    voxels.BindNear(*trace_, 11);
    glBindImageTexture(0, atlas_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE10);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky);
    trace_->SetInt("uSky", 10);
    trace_->SetInt("uHasSky", sky ? 1 : 0);
    trace_->SetFloat("uSkyLod", skyLod);
    trace_->SetFloat("uSkyScale", skyScale);
    trace_->SetFloat("uMaxDistance", 200.0f);
    glActiveTexture(GL_TEXTURE0);
    // (a work group a tile of 16 x 16 rays, a ray a thread, of each probe of the list. As Lumen's trace tiles: with
    // four rays one after another on a thread, the few probes of a still frame waited for the longest four.)
    trace_->SetInt("uTiles", (res_ + 15) / 16);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, counters_);
    glDispatchComputeIndirect(static_cast<GLintptr>(sizeof(uint32_t)));
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
}

}  // namespace se::gi
