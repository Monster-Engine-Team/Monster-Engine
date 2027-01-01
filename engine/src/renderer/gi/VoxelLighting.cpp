#include "engine/renderer/gi/VoxelLighting.h"

#include <glad/glad.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>

#include "engine/perf/FrameLog.h"
#include "engine/renderer/GpuMarks.h"

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"

namespace se::gi {

namespace {

constexpr uint32_t kBoundsBinding = 15;  // VoxBounds in voxel_march.glsl

// A shader of assets/shaders/gi, or a part of one, read once.
const std::string& Glsl(const std::string& name) {
    static std::unordered_map<std::string, std::string> read;
    std::string& text = read[name];
    if (text.empty()) text = ShaderPreprocessor::ProcessFile("assets/shaders/gi/" + name);
    return text;
}
const std::string& MarchSource() { return Glsl("voxel_march.glsl"); }

const std::string& TraceSource() {
    static const std::string s = MarchSource() + Glsl("voxel_radiance.glsl");
    return s;
}

// voxMarch under another name, stopped where `stops` says.
std::string MarchThat(const char* as, const char* stops, const char* distance = "voxDistance") {
    std::string       march = MarchSource();
    const std::string name = "bool voxMarch(vec3 o, vec3 d, float tMin,", hit = ", 0).r != 0u) {", skip = "uVoxSkip == 1";
    march = march.substr(march.find(name));
    march.replace(0, name.size(), as);
    constexpr std::string_view lookup = "voxDistance";
    march.replace(march.find(lookup), lookup.size(), distance);
    march.replace(march.find(hit), hit.size(), stops);
    march.replace(march.find(skip), skip.size(), "uVoxSkipNear == 1");
    return march;
}

const std::string& NearSource() {
    static const std::string s = Glsl("voxel_front.glsl") + "uniform int uVoxSkipNear;\n" +
                                 MarchThat("bool voxMarchNear(vec3 o, vec3 d, float tNear, float tMin,", ", 0).r != 0u && (t >= tNear || voxClump(k, c, t) || voxFront(k, c, o, d))) {");
    return s;
}

// traced_shadow.glsl, its buffers moved from the scene shaders' 4 and 5, which the GI's own have.
const std::string& TreeSource() {
    static const std::string s = [] {
        std::string t = ShaderPreprocessor::ProcessFile("assets/shaders/include/traced_shadow.glsl");
        for (const auto& [was, is] : {std::pair<std::string, std::string>{"binding = 4)", "binding = 11)"}, {"binding = 5)", "binding = 12)"}})
            if (const size_t at = t.find(was); at != std::string::npos) t.replace(at, was.size(), is);
        return t;
    }();
    return s;
}

const std::string& ShapesSource() {
    static const std::string s = TreeSource() + Glsl("voxel_known_shapes.glsl") +
                                 MarchThat("bool voxMarchElse(vec3 o, vec3 d, float tMin,",
                                           ", 0).r >= 1u << 30u && voxFront(k, c, o, d)) {", "voxOtherDistance") +
                                 Glsl("voxel_held.glsl");
    return s;
}

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[voxel lighting] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("voxel lighting: ") + name);
    return shader;
}

uint32_t Make3D(GLenum format, int w, int h, int d) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexStorage3D(GL_TEXTURE_3D, 1, format, w, h, d);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_3D, 0);
    return tex;
}

void Store(uint32_t& buf, size_t& capacity, const void* data, size_t bytes) {
    if (!buf) glGenBuffers(1, &buf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    if (bytes > capacity || capacity == 0) {
        capacity = std::max<size_t>(bytes, 256);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(capacity), nullptr, GL_DYNAMIC_DRAW);
    }
    if (bytes > 0 && data) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

}  // namespace

const char* VoxelLighting::TraceGlsl() { return TraceSource().c_str(); }
const char* VoxelLighting::MarchGlsl() { return MarchSource().c_str(); }
const char* VoxelLighting::NearGlsl() { return NearSource().c_str(); }

const std::string& VoxelLighting::ShapesGlsl() { return ShapesSource(); }

void VoxelLighting::SetShapes(const Shapes& shapes) {
    const bool same = shapes.Stamp == shapes_.Stamp && shapes.Count == shapes_.Count;
    shapes_ = shapes;
    if (!same)
        for (bool& a : again_) a = true;
}

void VoxelLighting::BindTree(ComputeShader& shader, const Shapes& shapes) {
    shader.SetInt("uOccluderCount", shapes.Count);
    shader.SetInt("uOccGlowing", 1);
    if (shapes.Count <= 0) return;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, shapes.Nodes);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, shapes.Items);
}

VoxelLighting::VoxelLighting() = default;
VoxelLighting::~VoxelLighting() { Shutdown(); }

bool VoxelLighting::Init(const VoxelLightingConfig& config) {
    Shutdown();
    config_        = config;
    config_.Levels = std::clamp(config_.Levels, 1, kMaxLevels);
    config_.Resolution = std::max(8, config_.Resolution / 4 * 4);
    clear_    = Make(MarchSource() + Glsl("voxel_clear.comp"), "clear");
    const std::string write = MarchSource() + TreeSource() + Glsl("voxel_known_shapes.glsl") + Glsl("voxel_write.glsl");
    voxelize_      = Make(write + Glsl("voxel_fill_clusters.comp"), "voxelize");
    voxelizePlain_ = Make(write + Glsl("voxel_fill_plain.comp"), "voxelize plain meshes");
    shade_    = MakeShade();
    lightSelect_ = Make(MarchSource() + Glsl("voxel_share.glsl") + Glsl("voxel_light_select.comp"), "light's list");
    select_   = Make(MarchSource() + Glsl("voxel_share.glsl") + Glsl("voxel_bounce_jobs.glsl") + Glsl("voxel_bounce_select.comp"), "bounced light's list");
    bounce_   = Make(TraceSource() + NearSource() + ShapesSource() + Glsl("voxel_anchor.glsl") + Glsl("voxel_bounce_jobs.glsl") + Glsl("voxel_bounce_trace.comp"), "bounced light");
    down_     = Make(MarchSource() + Glsl("voxel_down.comp"), "light mips");
    mean_     = Make(Glsl("voxel_material.comp"), "material");
    distance_ = Make("#define VOX_BUILD_BOUNDS\n" + MarchSource() + Glsl("voxel_distance.comp"), "empty distance");
    mixed_    = Make(MarchSource() + Glsl("voxel_mixed.comp"), "mixed voxels");
    if (!mixed_ || !clear_ || !voxelize_ || !shade_ || !lightSelect_ || !down_ || !mean_ || !select_ || !bounce_ || !distance_) return false;
    const int r = config_.Resolution, l = config_.Levels;
    mask_   = Make3D(GL_R32UI, r, r, r * l);
    glow_   = Make3D(GL_R32UI, r, r, r * l);
    albedo_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    normal_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    light_  = Make3D(GL_R32UI, r * 6, r, r * l);
    direct_ = Make3D(GL_R32UI, r * 6, r, r * l);
    for (LitBy& lit : litBy_) lit = {};
    bounceTex_ = Make3D(GL_RGBA16F, r / 2 * 6, r / 2, r / 2 * l);
    dist_       = Make3D(GL_R8UI, r, r, r * l);
    distWork_[0] = Make3D(GL_R8UI, r, r, r);
    distWork_[1] = Make3D(GL_R8UI, r, r, r);
    size_t capacity = 0;
    // Leave unfilled levels unbounded until their first full distance transform.
    glm::ivec4 initial[2 * kMaxLevels];
    for (int k = 0; k < kMaxLevels; ++k) {
        initial[2 * k]     = glm::ivec4(std::numeric_limits<int>::lowest());
        initial[2 * k + 1] = glm::ivec4(std::numeric_limits<int>::max());
    }
    Store(bounds_, capacity, initial, sizeof(initial));
    if (!bounds_) {
        Shutdown();
        return false;
    }
    for (bool& f : filled_) f = false;
    for (bool& f : bounceKnown_) f = false;
    for (bool& a : again_) a = false;
    nextBounce_ = 0, bounceTurn_ = 0;
    hurried_.clear(), noted_.clear(), parts_.clear(), plainIn_.clear();
    plainSignature_ = 0, plainAge_ = 1000;
    nextLight_ = fills_ = 0;
    ready_     = true;
    return true;
}

void VoxelLighting::Shutdown() {
    for (uint32_t* t : {&mask_, &glow_, &albedo_, &normal_, &light_, &direct_, &bounceTex_, &dist_, &distWork_[0], &distWork_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    for (uint32_t* b : {&workBuf_, &matBuf_, &lampBuf_, &meanBuf_, &jobBuf_, &lightJobBuf_, &hurryBuf_, &tallyBuf_, &bounds_})
        if (*b) glDeleteBuffers(1, b), *b = 0;
    workCapacity_ = lampCapacity_ = matCount_ = 0;
    clear_.reset(), voxelize_.reset(), voxelizePlain_.reset(), shade_.reset(), lightSelect_.reset(), down_.reset(), mean_.reset(), select_.reset(), bounce_.reset(), distance_.reset(), mixed_.reset();
    means_.clear();
    ready_ = false;
}

int VoxelLighting::LevelAt(const glm::vec3& p) const {
    for (int k = 0; k < config_.Levels; ++k) {
        const glm::vec3 g = (p - lowest_[k]) / VoxelSize(k);
        if (filled_[k] && glm::all(glm::greaterThanEqual(g, glm::vec3(1.0f))) && glm::all(glm::lessThan(g, glm::vec3(static_cast<float>(config_.Resolution) - 1.0f))))
            return k;
    }
    return -1;
}

void VoxelLighting::Materials(ClusterRenderer& clusters) {
    const size_t count = clusters.BucketCount();
    std::vector<glm::vec4> mats(count * 2, glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
    for (size_t b = 0; b < count; ++b) {
        const ClusterRenderer::Bucket& bucket = clusters.GetBucket(static_cast<int>(b));
        glm::vec4& albedo = mats[b * 2];
        glm::vec4& glow   = mats[b * 2 + 1];
        glow              = glm::vec4(bucket.Emissive * bucket.EmissiveFactor, 0.0f);
        if (const auto& look = bucket.Look) {
            // (As model.frag reads it: the map alone where there is one, else the colour.)
            albedo = glm::vec4(glm::length(glm::vec3(look->BaseColor)) < 0.01f ? glm::vec3(0.5f) : glm::vec3(look->BaseColor), look->Glass > 0.0f ? 0.0f : 1.0f);
            glow   = glm::vec4(look->EmissiveColor, 0.0f);
        }
    }
    size_t capacity = 0;
    if (matBuf_) glDeleteBuffers(1, &matBuf_), matBuf_ = 0;
    Store(matBuf_, capacity, mats.data(), mats.size() * sizeof(glm::vec4));
    mean_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, matBuf_);
    mean_->SetInt("uMap", 0);
    mean_->SetInt("uGlowMap", 1);
    for (size_t b = 0; b < count; ++b) {
        const auto& look = clusters.GetBucket(static_cast<int>(b)).Look;
        if (!look) continue;
        const bool map = look->Albedo && look->Albedo->GetId() != 0, glowMap = look->Emissive && look->Emissive->GetId() != 0 && glm::length(look->EmissiveColor) > 0.0f;
        if (!map && !glowMap) continue;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, map ? look->Albedo->GetId() : 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, glowMap ? look->Emissive->GetId() : 0);
        mean_->SetInt("uIndex", static_cast<int>(b));
        mean_->SetVec3("uTint", look->Tint);
        mean_->SetInt("uHasMap", map ? 1 : 0);
        mean_->SetInt("uHasGlowMap", glowMap ? 1 : 0);
        mean_->Dispatch(1, 1, 1);
    }
    glActiveTexture(GL_TEXTURE0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    matCount_ = count;
}

void VoxelLighting::BindTexels(ComputeShader& shader) const {
    const int r = config_.Resolution;
    shader.SetInt("uVoxRes", r);
    for (int k = 0; k < config_.Levels; ++k) {
        const glm::ivec3 turn = ((centre_[k] - r / 2) % r + r) % r;
        glUniform3i(glGetUniformLocation(shader.GetID(), ("uVoxTurn[" + std::to_string(k) + "]").c_str()), turn.x, turn.y, turn.z);
    }
}

void VoxelLighting::FillFrom(ComputeShader& shader, const glm::ivec3& from, const glm::ivec3& to) const {
    BindTexels(shader);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uTo"), to.x, to.y, to.z);
}

// A number asked for by a SE_GI_ switch, read once by its owner; fallback where it is not set.
static int NumberAsked(const char* name, int fallback) {
    const char* v = std::getenv(name);
    return v && v[0] ? std::atoi(v) : fallback;
}

void VoxelLighting::FillPart(ClusterRenderer& clusters, int level, const Box& part) {
    const glm::vec3  lo = lowest_[level];
    const float      s  = VoxelSize(level);
    const glm::ivec3 whole(config_.Resolution);
    // (Whole voxels: each one touched is cleared and filled again.)
    const glm::ivec3 from = glm::clamp(glm::ivec3(glm::floor((part.lo - lo) / s)), glm::ivec3(0), whole);
    const glm::ivec3 to   = glm::clamp(glm::ivec3(glm::ceil((part.hi - lo) / s)), glm::ivec3(0), whole);
    if (glm::any(glm::lessThanEqual(to, from))) return;
    FillVoxels(clusters, level, from, to, false);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    BuildDistance(level, from, to);
    AskAgain(level, from / 2, (to + 1) / 2);
}

// What has come or gone among the plain meshes since the last fill, each a part to fill again. False where that is too
// much, or not known: the levels whole. (SE_GI_PLAIN_PARTS=0: always, as before, for checks.)
bool VoxelLighting::RefreshPlain(const glm::vec3& eye) {
    static const bool parts   = NumberAsked("SE_GI_PLAIN_PARTS", 1) != 0;
    constexpr size_t  kMost   = 96;
    constexpr float   kWidest = 12.0f;  // m, the radius of a mesh filled by itself
    std::vector<glm::vec4> other;
    const auto away = [&](const glm::vec4& s) { return glm::distance(glm::vec3(s), eye) - s.w; };
    const auto note = [&](const glm::vec4& s) {
        if (std::find(other.begin(), other.end(), s) == other.end()) other.push_back(s);  // (the parts of one tree have its sphere)
    };
    for (auto& [id, in] : plainIn_) in.Here = false;
    if (plain_)
        for (const PlainMesh& m : *plain_) {
            const auto [in, fresh] = plainIn_.try_emplace(m.Id, PlainIn{m.Sphere});
            // (One that comes back may be missing from the voxels a level has gone into meanwhile.)
            if (fresh || (in->second.Gone >= 0 && in->second.Gone != fills_)) note(m.Sphere);
            in->second.Here = true, in->second.Gone = -1;
        }
    std::erase_if(plainIn_, [&](auto& entry) {
        PlainIn& in = entry.second;
        if (in.Here) return false;
        // (Far off a tree is a picture of itself from here on: it stands where it stood, and the voxels keep it.)
        const bool stays = parts && in.Sphere.w >= 0.0f && away(in.Sphere) > kPartNear;
        if (stays && in.Gone < 0) in.Gone = fills_;
        if (!stays) note(in.Sphere);
        return !stays;
    });
    if (!parts || !filled_[0] || other.size() > kMost) return false;
    if (std::any_of(other.begin(), other.end(), [&](const glm::vec4& s) { return s.w < 0.0f || s.w > kWidest; })) return false;
    std::sort(other.begin(), other.end(), [&](const glm::vec4& a, const glm::vec4& b) { return away(a) < away(b); });
    if (!other.empty() && away(other.front()) < kPartNear) still_ = 0;  // (a door that opened: the light behind it is waited for)
    for (const glm::vec4& s : other) parts_.push_back({glm::vec3(s) - s.w, glm::vec3(s) + s.w});
    return true;
}

// Some of those parts at each update: two while the first is near or many wait, else one every other update.
void VoxelLighting::NextParts(const glm::vec3& eye) {
    constexpr size_t kMany = 48;
    if (parts_.empty()) return;
    const bool   hurry = parts_.size() > kMany || glm::distance(glm::clamp(eye, parts_.front().lo, parts_.front().hi), eye) < kPartNear;
    const size_t count = std::min(hurry ? size_t{2} : static_cast<size_t>(plainAge_ & 1), parts_.size());
    for (size_t i = 0; i < count; ++i) Refresh(parts_[i].lo, parts_[i].hi);
    parts_.erase(parts_.begin(), parts_.begin() + static_cast<std::ptrdiff_t>(count));
}

// (SE_GI_FILL_WHOLE=1: from the original triangles at every level, for checks.)
ClusterDetail VoxelLighting::DetailAt(int level) const {
    static const bool whole = NumberAsked("SE_GI_FILL_WHOLE", 0) != 0;
    if (whole || level == 0) return {};
    return {0.5f * VoxelSize(level), level > 1 ? 0.125f * VoxelSize(level) : 0.0f};
}

void VoxelLighting::FillVoxels(ClusterRenderer& clusters, int level, const glm::ivec3& from, const glm::ivec3& to, bool dark) {
    clear_->Bind();
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(5, direct_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    clear_->SetInt("uLevel", level);
    clear_->SetInt("uDark", dark ? 1 : 0);
    FillFrom(*clear_, from, to);
    const glm::ivec3 groups = (to - from + 3) / 4;
    clear_->Dispatch(groups.x, groups.y, groups.z);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    const float     s  = VoxelSize(level);
    const glm::vec3 lo = lowest_[level];
    const Box       of{lo + glm::vec3(from) * s, lo + glm::vec3(to) * s};
    clusters.ClustersIn(of.lo, of.hi, DetailAt(level), work_);
    lastClusters_ += work_.size();
    if (work_.empty()) {
        FillPlain(level, of, from, to);
        return;
    }
    Store(workBuf_, workCapacity_, work_.data(), work_.size() * sizeof(glm::uvec2));
    const ClusterRenderer::GpuBuffers geo = clusters.Buffers();
    voxelize_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, geo.Vertices);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, geo.Indices);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, geo.Clusters);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, geo.Copies);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, workBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, matBuf_);
    BindShapes(*voxelize_);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    FillFrom(*voxelize_, from, to);
    voxelize_->SetInt("uLevel", level);
    voxelize_->SetInt("uWorkCount", static_cast<int>(work_.size()));
    voxelize_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr size_t kGroups = 65535;
    for (size_t first = 0; first < work_.size(); first += kGroups) {
        voxelize_->SetInt("uWorkFirst", static_cast<int>(first));
        voxelize_->Dispatch(static_cast<uint32_t>(std::min(kGroups, work_.size() - first)), 1, 1);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    FillPlain(level, of, from, to);
}

void VoxelLighting::BuildDistance(int level, const glm::ivec3& from0, const glm::ivec3& to0) {
    const glm::ivec3 whole(config_.Resolution);
    distance_->Bind();
    BindTexels(*distance_);
    distance_->SetInt("uLevel", level);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBoundsBinding, bounds_);
    const glm::ivec3 origin = centre_[level] - whole / 2;
    glUniform3i(glGetUniformLocation(distance_->GetID(), "uOrigin"), origin.x, origin.y, origin.z);
    distance_->SetInt("uResetBounds", from0 == glm::ivec3(0) && to0 == whole ? 1 : 0);
    static_assert(kDistanceCap <= 15, "Two voxel distances share one R8UI texel");
    distance_->SetInt("uCap", kDistanceCap);
    // x from the mask into a work texture, y into the other, z into the level's slab.
    const uint32_t from[3] = {mask_, distWork_[0], distWork_[1]}, to[3] = {distWork_[0], distWork_[1], dist_};
    for (int axis = 0; axis < 3; ++axis) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_3D, from[axis]);
        distance_->SetInt("uFrom", 0);
        glBindImageTexture(0, to[axis], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8UI);
        distance_->SetInt("uAxis", axis);
        distance_->SetInt("uFromMask", axis == 0 ? 1 : 0);
        distance_->SetInt("uToLevel", axis == 2 ? 1 : 0);
        // (Those that a voxel of the part is within reach of; the passes to come read further along their own axes.)
        glm::ivec3 first = glm::max(from0 - kDistanceCap, glm::ivec3(0)), past = glm::min(to0 + kDistanceCap, whole);
        for (int later = axis + 1; later < 3; ++later) first[later] = std::max(first[later] - kDistanceCap, 0), past[later] = std::min(past[later] + kDistanceCap, whole[later]);
        glUniform3i(glGetUniformLocation(distance_->GetID(), "uFirst"), first.x, first.y, first.z);
        glUniform3i(glGetUniformLocation(distance_->GetID(), "uPast"), past.x, past.y, past.z);
        const glm::ivec3 groups = (past - first + 3) / 4;
        distance_->Dispatch(groups.x, groups.y, groups.z);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
    }
    glBindTexture(GL_TEXTURE_3D, 0);
}

void VoxelLighting::MarkMixed(int finest, const Box* part) {
    mixed_->Bind();
    BindMarch(*mixed_, 8);
    BindNear(*mixed_, 10);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    for (int k = finest; k < config_.Levels; ++k) {
        glm::ivec3 first(0), past(config_.Resolution / 2);  // (blocks of 2)
        if (part) {
            const float block = 2.0f * VoxelSize(k);
            first = glm::clamp(glm::ivec3(glm::floor((part->lo - lowest_[k]) / block)) - 1, glm::ivec3(0), past);
            past  = glm::clamp(glm::ivec3(glm::ceil((part->hi - lowest_[k]) / block)) + 1, glm::ivec3(0), past);
            if (glm::any(glm::lessThanEqual(past, first))) continue;
        }
        const glm::ivec3 groups = (past - first + 3) / 4;
        mixed_->SetInt("uLevel", k);
        glUniform3i(glGetUniformLocation(mixed_->GetID(), "uFirstBlock"), first.x, first.y, first.z);
        glUniform3i(glGetUniformLocation(mixed_->GetID(), "uPastBlock"), past.x, past.y, past.z);
        mixed_->Dispatch(groups.x, groups.y, groups.z);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
}

void VoxelLighting::FillPlain(int level, const Box& of, const glm::ivec3& from, const glm::ivec3& to) {
    if (!plain_ || plain_->empty() || !voxelizePlain_) return;
    const float     s  = VoxelSize(level);
    const glm::vec3 lo = lowest_[level];
    voxelizePlain_->Bind();
    BindShapes(*voxelizePlain_);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    FillFrom(*voxelizePlain_, from, to);
    voxelizePlain_->SetInt("uLevel", level);
    voxelizePlain_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr uint32_t kGroups = 65535, kThreads = 128;
    for (const PlainMesh& m : *plain_) {
        if (!m.Vertices || !m.Indices || m.IndexCount < 3 || m.Stride < 6) continue;
        if (m.Sphere.w >= 0.0f && (glm::any(glm::lessThan(glm::vec3(m.Sphere) + m.Sphere.w, of.lo)) || glm::any(glm::greaterThan(glm::vec3(m.Sphere) - m.Sphere.w, of.hi)))) continue;
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.Vertices);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m.Indices);
        const uint32_t triangles = m.IndexCount / 3;
        voxelizePlain_->SetInt("uStride", static_cast<int>(m.Stride));
        voxelizePlain_->SetInt("uNormalAt", static_cast<int>(m.NormalAt));
        voxelizePlain_->SetInt("uTriCount", static_cast<int>(triangles));
        voxelizePlain_->SetMat4("uWorld", m.World);
        voxelizePlain_->SetMat4("uNormalWorld", glm::mat4(glm::transpose(glm::inverse(glm::mat3(m.World)))));
        voxelizePlain_->SetVec3("uColour", m.Albedo);
        voxelizePlain_->SetVec3("uGlowLight", m.Glow);
        for (uint32_t first = 0; first < triangles; first += kGroups * kThreads) {
            voxelizePlain_->SetInt("uFirstTri", static_cast<int>(first));
            voxelizePlain_->Dispatch(std::min(kGroups, (triangles - first + kThreads - 1) / kThreads), 1, 1);
        }
        ++lastPlain_;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

glm::vec3 VoxelLighting::MeanColour(uint32_t texture) {
    if (!texture || !mean_) return glm::vec3(1.0f);
    if (const auto known = means_.find(texture); known != means_.end()) return known->second;
    glm::vec4 two[2] = {glm::vec4(1.0f), glm::vec4(0.0f)};
    if (!meanBuf_) glGenBuffers(1, &meanBuf_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, meanBuf_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof two, two, GL_DYNAMIC_READ);
    mean_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, meanBuf_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    mean_->SetInt("uMap", 0);
    mean_->SetInt("uGlowMap", 1);
    mean_->SetInt("uIndex", 0);
    mean_->SetVec3("uTint", glm::vec3(1.0f));
    mean_->SetInt("uHasMap", 1);
    mean_->SetInt("uHasGlowMap", 0);
    mean_->Dispatch(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, meanBuf_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof two, two);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    const glm::vec3 mean(two[0]);
    return means_[texture] = glm::any(glm::isnan(mean)) ? glm::vec3(0.5f) : mean;
}

// m round what moves or was filled again: as far as its shadow is followed at once (further off, within DirectShare turns).
constexpr float kShadowReach = 3.0f;
const glm::ivec3 kNotCarried{1 << 24};
constexpr int   kMostShare   = 64;  // (as voxel_share.glsl)

// SE_GI_HURRY=0: every block in its turn, as at rest (for checks). -1: not asked.
static int HurryAsked() {
    static const int asked = [] { const char* v = std::getenv("SE_GI_HURRY"); return v && v[0] ? std::max(std::atoi(v), 0) : -1; }();
    return asked;
}

void VoxelLighting::Light(int level, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps, bool whole, const glm::ivec3& moved) {
    const int r = config_.Resolution, lampCount = static_cast<int>(lamps.size());
    // (SE_GI_LIGHT_SHARE=1: the whole level every time, as before: for checks.)
    static const int shareAsked = [] { const char* v = std::getenv("SE_GI_LIGHT_SHARE"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    const int        share      = shareAsked ? shareAsked : std::max(config_.LightShare, 1);
    // What has changed since the level was lit: a light by more than 2 % (the exposure is in them,
    // and drifts), a place by 5 cm (a fifth of the finest voxel) or a direction by 1.5 degrees (a
    // torch in a hand is never quite still). Lamps are told by what they are, not by their place in
    // the list, which is sorted by how far they are.
    auto apart = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) > 0.02f * std::max(glm::length(a), glm::length(b)); };
    auto same  = [&](const Lamp& a, const Lamp& b) {
        const glm::vec3 lit = glm::vec3(b.ColorIntensity) * (b.ColorIntensity.w / exposure_);
        return a.PosRange.w == b.PosRange.w && a.Extra == b.Extra && a.DirCone.w == b.DirCone.w && glm::distance(glm::vec3(a.PosRange), glm::vec3(b.PosRange)) < 0.05f &&
               glm::distance(glm::vec3(a.DirCone), glm::vec3(b.DirCone)) < 0.026f && !apart(glm::vec3(a.ColorIntensity) * a.ColorIntensity.w, lit);
    };
    const auto bare = [&](Lamp l) { l.ColorIntensity.w /= exposure_; return l; };
    LitBy& was = litBy_[level];
    if (apart(was.SunLight, sunLight / exposure_) || (glm::dot(sunLight, sunLight) > 0.0f && glm::length(was.SunDir - sunDir) > 0.002f)) whole = true, still_ = 0;
    // (SE_GI_DIRECT_SHARE=1: the shadow rays every turn, for checks.)
    static const int directAsked = [] { const char* v = std::getenv("SE_GI_DIRECT_SHARE"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    static const int budgetAsked = [] { const char* v = std::getenv("SE_GI_LIGHT_BUDGET"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    const int        lightBudget = budgetAsked ? budgetAsked : std::max(config_.LightBudget, 1) * (settling_ > 0 ? 4 : 1);
    const int        directShare = directAsked ? directAsked : std::max(config_.DirectShare, 1);
    bool             directAll   = whole;  // (an exposure that drifts leaves the kept light as it is: uKept)
    if (std::abs(was.Exposure - exposure_) > 0.02f * exposure_) whole = true;
    static thread_local std::vector<Lamp> sent, kept;
    kept.clear();
    sent = lamps;
    size_t from = 0;  // (both lists keep their order but for a few: the search goes on from the last one found)
    static thread_local std::vector<uint8_t> apart0, cameAt;
    static thread_local std::vector<Lamp>    turned;  // came to rest, or began to move: the kept light gains or loses it
    apart0.clear(), cameAt.clear(), turned.clear();
    std::vector<uint8_t>& found = lampFound_;
    found.assign(was.Lamps.size(), 0);
    for (size_t n = 0; n < lamps.size(); ++n) {
        const Lamp&   l     = lamps[n];
        const uint8_t moves = n >= static_cast<size_t>(standing_) ? 1 : 0;
        apart0.push_back(moves);
        bool known = false;
        for (size_t k = 0; k < was.Lamps.size() && !known; ++k) {
            const size_t at = (from + k) % was.Lamps.size();
            if (found[at] || !same(was.Lamps[at], l)) continue;
            known = true, found[at] = 1, from = at + 1;
            if (was.Apart[at] != moves) turned.push_back(was.Lamps[at]);
            kept.push_back(was.Lamps[at]);  // (as it was lit by, so that a slow drift adds up)
        }
        cameAt.push_back(known ? 0 : 1);
        if (!known) sent.push_back(l), kept.push_back(bare(l));
    }
    const size_t gone = sent.size();
    for (size_t k = 0; k < was.Lamps.size(); ++k)
        if (!found[k]) sent.push_back(was.Lamps[k]);
    const int changed = static_cast<int>(sent.size() - lamps.size());
    if (changed > 0) still_ = 0;
    if (HurryAsked() != 0 && config_.HurryFor > 0 && config_.Bounce) HurryLamps(sent, lamps.size(), gone);
    // (Of what follows the lamps, Extra says how it is lit: x, the shadow rays again; y, within the budget.)
    size_t entry = lamps.size();
    for (size_t n = 0; n < lamps.size(); ++n)  // (a lamp that has come is the last kept with its own numbers)
        if (cameAt[n]) sent[entry++].Extra = glm::vec4(apart0[n] ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f);
    for (size_t k = 0; k < was.Lamps.size(); ++k)
        if (!found[k]) sent[entry++].Extra = glm::vec4(was.Apart[k] ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f);
    was.Lamps.swap(kept);
    was.Apart.swap(apart0);
    for (Lamp& l : turned) l.Extra = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), sent.push_back(l);
    for (const glm::vec4& s : stale_[level]) {
        Lamp l{};
        l.PosRange = s;
        l.Extra    = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        sent.push_back(l);
    }
    stale_[level].clear();
    // (Round these only what comes from all round is new: the lamps' own light was worked out when they changed.
    // SE_GI_HURRY_RAYS=0: their shadow rays only in the update they changed in, for checks.)
    static const bool raysAsked = NumberAsked("SE_GI_HURRY_RAYS", 1) != 0;
    const bool        hurryRays = raysAsked && !bouncesOnly_;
    if (HurryAsked() != 0 && config_.HurryFor > 0 && config_.Bounce)
        for (const Hurried& h : hurried_) sent.push_back(h.lamp), sent.back().Extra = glm::vec4(hurryRays && !h.apart ? 1.0f : 0.0f, 1.0f, 0.0f, 0.0f);
    const int count = static_cast<int>(sent.size() - lamps.size());
    if (changed > 64) whole = directAll = true;
    if (was.Kept <= 0.0f || exposure_ > 64.0f * was.Kept || was.Kept > 64.0f * exposure_) whole = directAll = true;
    if (directAll) was.Kept = exposure_;
    if (whole) was.Exposure = exposure_;
    if (directAll) {
        was.SunDir = sunDir, was.SunLight = sunLight / exposure_, was.Lamps.clear();
        for (const Lamp& l : lamps) was.Lamps.push_back(bare(l));
    }  // (which of them are apart is the same list)
    Store(lampBuf_, lampCapacity_, sent.data(), sent.size() * sizeof(Lamp));  // (the lamps, then those that changed)
    lastShared_ = !whole && share > 1;
    const int blocks = (r + 3) / 4;
    if (!lightJobBuf_) {
        glGenBuffers(1, &lightJobBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lightJobBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>((4 + static_cast<size_t>(r) * r * r * 3 / 2) * sizeof(uint32_t)), nullptr, GL_DYNAMIC_COPY);  // (twice what a dense forest fills)
    }
    const uint32_t none[4] = {0, 1, 1, 0};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, lightJobBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, lightJobBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, lampBuf_);
    lightSelect_->Bind();
    BindMarch(*lightSelect_, 8);
    lightSelect_->SetInt("uLevel", level);
    lightSelect_->SetInt("uLampCount", lampCount);
    lightSelect_->SetInt("uLightShare", whole ? 1 : share);
    lightSelect_->SetInt("uLightTurn", static_cast<int>(lightTurn_[level]++ % static_cast<uint32_t>(kMostShare * directShare)));
    BindTally(*lightSelect_, level, whole ? 1 << 24 : lightBudget);
    lightSelect_->SetInt("uDirectShare", directShare);
    glUniform3i(glGetUniformLocation(lightSelect_->GetID(), "uMoved"), moved.x, moved.y, moved.z);
    lightSelect_->SetInt("uDirectAll", directAll ? 1 : 0);
    lightSelect_->SetInt("uChangedCount", directAll ? 0 : count);
    lightSelect_->Dispatch((blocks + 3) / 4, (blocks + 3) / 4, (blocks + 3) / 4);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    if (marks_) marks_->Mark("voxels: light's list");
    shade_->Bind();
    if (bindArriving_) {
        bindArriving_(*shade_);
        shade_->SetFloat("uArrivingScale", exposureWas_ > 0.0f ? exposure_ / exposureWas_ : 1.0f);
    }
    BindMarch(*shade_, 8);
    BindNear(*shade_, 10);
    shade_->SetFloat("uKept", was.Kept / std::max(exposure_, 1e-12f));
    glBindImageTexture(0, direct_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_R32UI);
    glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, lampBuf_);
    shade_->SetInt("uLevel", level);
    shade_->SetInt("uLampCount", lampCount);
    shade_->SetInt("uStanding", standing_);
    // (SE_GI_VOXEL_SURFACE=0: the lamps' light at the voxel's centre, as before: for checks.)
    static const bool atSurface = [] { const char* v = std::getenv("SE_GI_VOXEL_SURFACE"); return !(v && v[0] == '0'); }();
    shade_->SetInt("uAtSurface", atSurface ? 1 : 0);
    // (SE_GI_SUN_WHOLE=1: whole voxels stop the sun, one ray a side, as before, for checks.)
    static const bool sunWhole = [] { const char* v = std::getenv("SE_GI_SUN_WHOLE"); return v && v[0] == '1'; }();
    shade_->SetInt("uSunWhole", sunWhole ? 1 : 0);
    BindBounce(*shade_, 9);
    shade_->SetVec3("uSunDir", sunDir);
    shade_->SetVec3("uSunLight", sunLight);
    // (SE_GI_SUN_GLASS=0: the sun on the voxels whole, through glass or not, as before: for checks.)
    static const bool glassOn = [] { const char* v = std::getenv("SE_GI_SUN_GLASS"); return !(v && v[0] == '0'); }();
    const bool        glass   = glassOn && sunGlassOn_ && sunGlassColour_ != 0 && sunGlassDepth_ != 0;
    shade_->SetInt("uSunGlassOn", glass ? 1 : 0);
    if (sunGlassColour_ != 0 && sunGlassDepth_ != 0) {
        glActiveTexture(GL_TEXTURE14);
        glBindTexture(GL_TEXTURE_2D_ARRAY, sunGlassColour_);
        glActiveTexture(GL_TEXTURE15);
        glBindTexture(GL_TEXTURE_2D_ARRAY, sunGlassDepth_);
        glActiveTexture(GL_TEXTURE0);
        shade_->SetInt("uSunGlassColour", 14);
        shade_->SetInt("uSunGlassDepth", 15);
        for (int k = 0; k < 4; ++k) shade_->SetMat4("uSunGlassMatrix[" + std::to_string(k) + "]", sunGlassMatrix_[k]);
    }
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, lightJobBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    if (marks_) marks_->Mark("voxels: lit");
}

std::shared_ptr<ComputeShader> VoxelLighting::MakeShade() const {
    const std::string more = arriving_.empty() ? "" : "#define SE_ARRIVING\nuniform float uArrivingScale;\n" + arriving_;
    return Make(MarchSource() + NearSource() + BounceGlsl() + more + Glsl("voxel_light.comp"), "light");
}

void VoxelLighting::SetArriving(const std::string& glsl, std::function<void(ComputeShader&)> bind) {
    const bool same = glsl == arriving_;
    bindArriving_ = std::move(bind);
    if (same) return;
    arriving_ = glsl;
    if (!shade_) return;
    if (auto made = MakeShade()) shade_ = made;
    else arriving_.clear(), bindArriving_ = nullptr;
}

int VoxelLighting::HurryLevel() const {
    return hurried_.empty() ? -1 : LevelAt(glm::vec3(hurried_.back().lamp.PosRange));
}

void VoxelLighting::SetMovers(const std::vector<Mover>& movers) {
    movers_.clear(), moversWere_.clear(), movingGlows_.clear();
    for (const Mover& m : movers) {
        if (glm::dot(m.Glow, m.Glow) > 0.0f) movingGlows_.push_back({m.Box, m.Glow});
        if (movers_.size() >= 5 * kMaxMovers) break;
        const glm::mat4 in = glm::inverse(m.Box), had = glm::inverse(m.Was);
        for (int r = 0; r < 3; ++r) moversWere_.push_back({had[0][r], had[1][r], had[2][r], had[3][r]});
        for (int r = 0; r < 3; ++r) movers_.push_back({in[0][r], in[1][r], in[2][r], in[3][r]});
        movers_.push_back(glm::vec4(m.Color, 0.0f)), movers_.push_back(glm::vec4(m.Glow, 0.0f));
        if (m.Moved) Stale(glm::vec3(m.Box[3]), kShadowReach);
        // What it let through or kept out is lit again at once, as round a lamp that changed.
        if (m.Moved && (m.Panel || glm::dot(m.Glow, m.Glow) > 0.0f) && HurryAsked() != 0) still_ = 0, Hurry(glm::vec3(m.Box[3]), config_.MoverReach);
    }
}

std::vector<VoxelLighting::Glowing> VoxelLighting::Glows(const glm::vec3& eye, size_t most) const {
    std::vector<Glowing> all = movingGlows_;
    all.insert(all.end(), glows_.begin(), glows_.end());
    for (Glowing& g : all) g.Light *= GlowScale();
    const auto gives = [&](const Glowing& g) {
        const float a = glm::length(glm::vec3(g.Box[0])), b = glm::length(glm::vec3(g.Box[1])), c = glm::length(glm::vec3(g.Box[2]));
        const glm::vec3 to = glm::vec3(g.Box[3]) - eye;
        return glm::dot(g.Light, glm::vec3(0.2126f, 0.7152f, 0.0722f)) * (a * b + b * c + c * a) / std::max(glm::dot(to, to), 1.0f);
    };
    if (all.size() > most) std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(most), all.end(), [&](const Glowing& a, const Glowing& b) { return gives(a) > gives(b); }), all.resize(most);
    return all;
}

void VoxelLighting::Stale(const glm::vec3& at, float reach) {
    for (std::vector<glm::vec4>& level : stale_)
        if (level.size() < 64) level.push_back(glm::vec4(at, reach));
}

void VoxelLighting::BindTally(ComputeShader& shader, int slot, int budget) {
    constexpr int kSlots = 2 * kMaxLevels;
    if (!tallyBuf_) {
        const std::vector<uint32_t> none(static_cast<size_t>(2 * kSlots) * 4, 0u);
        glGenBuffers(1, &tallyBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, tallyBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(none.size() * sizeof(uint32_t)), none.data(), GL_DYNAMIC_COPY);
    }
    const uint32_t zero[4] = {0, 0, 0, 0};
    const int      now     = 2 * slot + static_cast<int>(tallyTurn_[slot]++ & 1u);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, tallyBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, now * static_cast<GLintptr>(sizeof zero), sizeof zero, zero);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, tallyBuf_);
    shader.SetInt("uTally", now);
    shader.SetInt("uTallyWas", now ^ 1);
    shader.SetInt("uBudget", budget);
    // (The bounce's in sides of blocks of 2 voxels, the light's in blocks of 4: about eight times fewer.)
    static const int asked   = NumberAsked("SE_GI_HURRY_BUDGET", 0);
    const bool       carried = !hurried_.empty() && std::all_of(hurried_.begin(), hurried_.end(), [](const Hurried& h) { return h.carried; });
    const int        hurry   = std::max(asked ? asked : carried ? config_.HurryBudgetCarried : config_.HurryBudget, 8);
    shader.SetInt("uHurryBudget", slot < kMaxLevels ? hurry / 8 : hurry);
}

const char* VoxelLighting::ChangedGlsl() { return Glsl("voxel_changed.glsl").c_str(); }

void VoxelLighting::BindChanged(ComputeShader& shader, bool pixels) const {
    static const int probes = std::max(NumberAsked("SE_GI_SINCE", config_.KeepFewest), 0);
    static const int last   = std::max(NumberAsked("SE_GI_SINCE_LAST", config_.KeepFewestLast), 0);
    const int fewest = pixels ? last : probes;
    const int count  = probes > 0 ? static_cast<int>(changed_.size()) : 0;
    shader.SetInt("uChangedCount", count);
    for (int i = 0; i < count; ++i) {
        const std::string at = "[" + std::to_string(i) + "]";
        shader.SetVec4("uChangedAt" + at, changed_[i].Ball);
        // (What was seen while the voxels were still without light is no light to start from.)
        static const int unlit = NumberAsked("SE_GI_UNLIT", config_.UnlitFor);
        const bool       none  = changed_[i].Unlit && changed_[i].Age < unlit;
        shader.SetFloat("uChangedKept" + at, none ? 0.0f : static_cast<float>(std::max(changed_[i].Age / 2, fewest)));
    }
}

void VoxelLighting::HurryLamps(const std::vector<Lamp>& sent, size_t come, size_t gone) {
    // (SE_GI_SWAY=0: every lamp that changed at all, as before, for checks.)
    static const bool swayAsked = NumberAsked("SE_GI_SWAY", 1) != 0;
    constexpr float   kSameLamp = 1.0f, kMoved = 0.25f, kTurned = 0.174f, kBrighter = 0.1f;  // m, m, radians (10 degrees), a share
    // (All round it: what a lamp lights sends the light everywhere.)
    const auto rush = [&](const Lamp& l, bool carriedOn) { Hurry(glm::vec3(l.PosRange), std::min(l.PosRange.w, config_.MoverReach), carriedOn, carriedOn && Apart(l)); };
    const auto alike = [](const Lamp& a, const Lamp& b, float reach) {
        return a.PosRange.w == b.PosRange.w && a.DirCone.w == b.DirCone.w && glm::distance(glm::vec3(a.PosRange), glm::vec3(b.PosRange)) < reach;
    };
    const auto light = [](const Lamp& l) { return glm::vec3(l.ColorIntensity) * l.ColorIntensity.w; };
    const auto sways = [&](const Lamp& a, const Lamp& b) {
        return alike(a, b, kMoved) && glm::distance(glm::vec3(a.DirCone), glm::vec3(b.DirCone)) < kTurned &&
               glm::length(light(a) - light(b)) < kBrighter * std::max(glm::length(light(a)), glm::length(light(b)));
    };
    // (Carried about further off than the second level goes, a torch has the voxels' next turns: seconds late at a distance is not seen.)
    const float reach = 0.5f * static_cast<float>(config_.Resolution) * VoxelSize(1);
    const glm::vec3 middle = lowest_[0] + 0.5f * static_cast<float>(config_.Resolution) * VoxelSize(0);
    const auto carried = [&](const Lamp& a, const Lamp& b) {
        return glm::distance(glm::vec3(b.PosRange), middle) > reach && glm::length(light(a) - light(b)) < kBrighter * std::max(glm::length(light(a)), glm::length(light(b)));
    };
    std::vector<uint8_t> paired(sent.size(), 0);
    for (size_t n = come; n < gone; ++n) {
        Lamp now = sent[n];
        now.ColorIntensity.w /= exposure_;  // (those gone are kept so)
        size_t old = gone;
        while (old < sent.size() && (paired[old] || !alike(sent[old], now, kSameLamp))) ++old;
        const bool there = old < sent.size();
        if (there) paired[old] = 1;
        auto last = std::find_if(rushed_.begin(), rushed_.end(), [&](const Lamp& l) { return alike(l, now, kSameLamp); });
        if (last == rushed_.end()) {
            if (rushed_.size() >= 64) rushed_.erase(rushed_.begin());
            last = rushed_.insert(rushed_.end(), there ? sent[old] : now);
        }
        if (swayAsked && there && (sways(*last, now) || carried(*last, now))) continue;
        const bool same = there && glm::length(light(*last) - light(now)) < kBrighter * glm::length(light(now));
        *last           = now;
        rush(now, same);
    }
    for (size_t k = gone; k < sent.size(); ++k)
        if (!paired[k]) rush(sent[k], false);
}

bool VoxelLighting::Apart(const Lamp& lamp) const {
    return std::any_of(lampsNow_.begin() + standing_, lampsNow_.end(), [&](const Lamp& l) { return l.PosRange == lamp.PosRange && l.DirCone == lamp.DirCone; });
}

// Which lamps are on the move: the voxels keep the light of those that stand, and work out that of the others each time.
// With all of them kept, a torch that swung had every lamp's shadow sent again wherever it reached.
void VoxelLighting::NoteLamps(const std::vector<Lamp>& lamps) {
    // (SE_GI_CARRIED_APART=0: none apart, as before, for checks.)
    static const int most = NumberAsked("SE_GI_CARRIED_APART", config_.CarriedApart);
    constexpr float  kSame = 1.0f, kMoved = 0.05f, kTurned = 0.026f;  // m, m, radians (1.5 degrees): as Light tells a lamp has changed
    constexpr int    kRests = 60;                                     // updates
    static thread_local std::vector<Lamp> moving;
    moving.clear(), lampsNow_.clear();
    for (Noted& n : noted_) n.seen = false;
    size_t from = 0;
    for (const Lamp& l : lamps) {
        const size_t count = noted_.size();
        size_t       at    = count;
        for (size_t k = 0; k < count && at == count; ++k) {
            const Noted& n = noted_[(from + k) % count];
            if (!n.seen && n.lamp.PosRange.w == l.PosRange.w && n.lamp.DirCone.w == l.DirCone.w && glm::distance(glm::vec3(n.lamp.PosRange), glm::vec3(l.PosRange)) < kSame)
                at = (from + k) % count;
        }
        if (at == count) noted_.push_back({l});
        Noted& n = noted_[at];
        n.seen = true, from = at + 1;
        ++n.rest;
        const bool moved = glm::distance(glm::vec3(n.lamp.PosRange), glm::vec3(l.PosRange)) > kMoved || glm::distance(glm::vec3(n.lamp.DirCone), glm::vec3(l.DirCone)) > kTurned;
        if (moved) n.lamp = l, n.rest = 0, n.moves = true;
        else if (n.rest > kRests) n.moves = false;
        const bool bounce = std::abs(l.Extra.z - 1.0f) < 0.5f;  // (light a surface sends back: no lamp of the voxels')
        if (n.moves && !bounce && static_cast<int>(moving.size()) < most) moving.push_back(l);
        else lampsNow_.push_back(l);
    }
    std::erase_if(noted_, [](const Noted& n) { return !n.seen; });
    standing_ = static_cast<int>(lampsNow_.size());
    lampsNow_.insert(lampsNow_.end(), moving.begin(), moving.end());
}

void VoxelLighting::Hurry(const glm::vec3& at, float reach, bool carried, bool apart) {
    ++rushes_;
    std::erase_if(changed_, [&](const Changed& c) { return glm::distance(glm::vec3(c.Ball), at) < 0.5f; });
    if (changed_.size() >= 8) changed_.erase(changed_.begin());
    changed_.push_back({glm::vec4(at, reach), 0});
    Lamp l{};
    l.PosRange = glm::vec4(at, reach);
    auto same  = std::find_if(hurried_.begin(), hurried_.end(), [&](const Hurried& h) { return glm::distance(glm::vec3(h.lamp.PosRange), at) < 0.5f; });
    if (same != hurried_.end()) hurried_.erase(same);
    else if (hurried_.size() >= 8) hurried_.erase(hurried_.begin());
    hurried_.push_back({l, HurryAsked() > 1 ? HurryAsked() : config_.HurryFor, carried, apart});
}

void VoxelLighting::BindBounceJobs(ComputeShader& shader, int level, uint32_t turn) const {
    const glm::ivec3 first = centre_[level] - config_.Resolution / 2;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, jobBuf_);
    glBindImageTexture(0, bounceTex_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    shader.SetInt("uLevel", level);
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uTurn"), turn);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uFirst"), first.x, first.y, first.z);
}

// The level's blocks from first on, short of past, have been filled again: their next two turns look at those without light.
void VoxelLighting::AskAgain(int level, const glm::ivec3& first, const glm::ivec3& past) {
    if (!config_.Bounce || !jobBuf_) return;
    bounceFresh_[level] = 2;
    select_->Bind();
    BindMarch(*select_, 8);
    BindBounceJobs(*select_, level, bounceLevelTurn_[level]);
    select_->SetInt("uPass", 2);
    glUniform3i(glGetUniformLocation(select_->GetID(), "uPartFirst"), first.x, first.y, first.z);
    glUniform3i(glGetUniformLocation(select_->GetID(), "uPartPast"), past.x, past.y, past.z);
    const int groups = (config_.Resolution / 2 + 3) / 4;
    select_->Dispatch(groups, groups, groups);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

void VoxelLighting::RunBounce(int level, int pass, const glm::ivec3& wasFirst) {
    constexpr uint32_t kJobs = 1u << 17;
    const int          h     = config_.Resolution / 2;
    const uint32_t     none[8] = {0, 1, 1, 0, 0, 0, 0, 0};
    if (!jobBuf_) {
        glGenBuffers(1, &jobBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, jobBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof none + kJobs * 4, nullptr, GL_DYNAMIC_DRAW);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, jobBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    // While the light changes nothing of the last time is kept, and each block sends the same rays every
    // time: what it holds then moves only as the light does. With new ones each time the light in a room
    // with a hatch opening trembled by an eighth from frame to frame. (SE_GI_BOUNCE_STEADY=0: new ones.)
    static const bool steady   = [] { const char* v = std::getenv("SE_GI_BOUNCE_STEADY"); return !(v && v[0] == '0'); }();
    static const int  freshAsked = NumberAsked("SE_GI_HURRY_FRESH", 0);
    const bool        fresh    = !hurried_.empty() && still_ < (freshAsked ? freshAsked : freshFor_ > config_.HurryFresh ? config_.FillForget : config_.HurryFresh);
    const bool        changing = fresh && steady;
    select_->Bind();
    BindMarch(*select_, 8);
    BindBounceJobs(*select_, level, bounceLevelTurn_[level]);
    select_->SetInt("uPass", pass);
    static const int budgetAsked = [] { const char* v = std::getenv("SE_GI_BOUNCE_BUDGET"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    if (pass == 0) BindTally(*select_, kMaxLevels + level, budgetAsked ? budgetAsked : std::max(config_.BounceBudget, 1) * (settling_ > 0 ? 4 : 1));
    select_->SetInt("uShare", std::max(1, config_.BounceShare) * (still_ > config_.RestAfter || !hurried_.empty() ? std::max(1, config_.BounceRest) : 1));
    if (!hurried_.empty()) {
        static thread_local std::vector<Lamp> near1;
        near1.clear();
        for (const Hurried& h : hurried_) near1.push_back(h.lamp);
        Store(hurryBuf_, hurryCapacity_, near1.data(), near1.size() * sizeof(Lamp));
    } else if (!hurryBuf_) {
        const Lamp none1{};
        Store(hurryBuf_, hurryCapacity_, &none1, sizeof none1);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, hurryBuf_);
    select_->SetInt("uHurried", static_cast<int>(hurried_.size()));
    static const int every = std::max(NumberAsked("SE_GI_HURRY_EVERY", config_.HurryEvery), 1);
    select_->SetInt("uHurryEvery", every);
    select_->SetInt("uMips", config_.Mips ? 1 : 0);
    select_->SetInt("uFresh", bounceFresh_[level] > 0 ? 1 : 0);
    // (SE_GI_ASK_BURIED=1: the sides inside walls traced again after each fill, as before, for checks.)
    static const bool askBuried = NumberAsked("SE_GI_ASK_BURIED", 0) != 0;
    select_->SetInt("uAskBuried", askBuried ? 1 : 0);
    if (pass == 0 && bounceFresh_[level] > 0) --bounceFresh_[level];
    glUniform3i(glGetUniformLocation(select_->GetID(), "uWasFirst"), wasFirst.x, wasFirst.y, wasFirst.z);
    const int groups = (h + 3) / 4;
    select_->Dispatch(groups, groups, groups);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (pass == 0) bounceDue_ = {level, changing, fresh};
    if (marks_) marks_->Mark("voxels: bounce's list");
}

void VoxelLighting::TraceBounce() {
    if (bounceDue_.Level < 0) return;
    const int level = bounceDue_.Level;
    bounceDue_.Level = -1;
    bounce_->Bind();
    Bind(*bounce_, 8);
    BindNear(*bounce_, 10);
    BindShapes(*bounce_);
    BindBounceJobs(*bounce_, level, bounceDue_.Changing ? 0u : bounceTurn_);
    glActiveTexture(GL_TEXTURE11);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_);
    glActiveTexture(GL_TEXTURE0);
    bounce_->SetInt("uSky", 11);
    bounce_->SetInt("uHasSky", sky_ ? 1 : 0);
    bounce_->SetFloat("uSkyLod", skyLod_);
    bounce_->SetFloat("uSkyScale", skyScale_);
    bounce_->SetInt("uMaxFrames", bounceDue_.Fresh ? 1 : std::max(1, config_.BounceFrames));
    // (SE_GI_BURIED=0: what is inside a wall lights it, as before, for checks.)
    static const bool buried = [] { const char* v = std::getenv("SE_GI_BURIED"); return !(v && v[0] == '0'); }();
    bounce_->SetInt("uBuried", buried ? 1 : 0);
    static const int diag = [] { const char* v = std::getenv("SE_GI_BOUNCE_DIAG"); return v && v[0] ? std::atoi(v) : 0; }();
    bounce_->SetInt("uDiag", diag);
    bounce_->SetFloat("uMaxRay", config_.BounceMaxRay);
    bounce_->SetFloat("uMaxDistance", 200.0f);
    bounce_->SetFloat("uScale", bounceExposure_[level] > 0.0f ? exposure_ / bounceExposure_[level] : 1.0f);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, jobBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    bounceExposure_[level] = exposure_;
    ++bounceTurn_, ++bounceLevelTurn_[level];
}

// The voxels that have come into a level gone by `moved`, along one axis: a slab as thick as the way it went.
glm::ivec3 VoxelLighting::NewFrom(const glm::ivec3& moved, int axis) const {
    glm::ivec3 from(0);
    if (moved[axis] > 0) from[axis] = config_.Resolution - moved[axis];
    return from;
}
glm::ivec3 VoxelLighting::NewTo(const glm::ivec3& moved, int axis) const {
    glm::ivec3 to(config_.Resolution);
    if (moved[axis] < 0) to[axis] = -moved[axis];
    return to;
}

int VoxelLighting::NextLevel(int& turn) const {
    const int close = std::min(config_.NearLevels, config_.Levels), away = config_.Levels - close, cycle = 2 * close + (away > 0 ? 1 : 0);
    const int now = turn, at = now % cycle;
    turn          = (turn + 1) % (cycle * std::max(away, 1));
    return at < 2 * close ? at % close : close + now / cycle;
}

glm::ivec3 VoxelLighting::PlaceFor(int level, const glm::vec3& eye) const {
    constexpr int kStep = 4;  // voxels: whole blocks of those lit together (voxel_light_select.comp), and of the bounced light
    const float   s     = VoxelSize(level);
    glm::ivec3    at    = kStep * glm::ivec3(glm::round(eye / (static_cast<float>(kStep) * s)));
    for (int a = 0; a < 3 && filled_[level]; ++a)
        if (std::abs(eye[a] / s - static_cast<float>(centre_[level][a])) <= static_cast<float>(config_.RefillMoved)) at[a] = centre_[level][a];
    return at;
}

int VoxelLighting::FurthestBehind(const glm::vec3& eye) const {
    // (SE_GI_FOLLOW_FINEST=1: the finest first, as before, for checks: the others then fell so far behind that they were filled whole.)
    static const bool finest = NumberAsked("SE_GI_FOLLOW_FINEST", 0) != 0;
    int               most = 0, which = -1;
    for (int k = 0; k < config_.Levels; ++k) {
        const glm::ivec3 gone   = glm::abs(PlaceFor(k, eye) - centre_[k]);
        const int        behind = again_[k] ? 1 << 20 : std::max(gone.x, std::max(gone.y, gone.z));
        if (behind > most && !(finest && which >= 0)) most = behind, which = k;
    }
    return which;
}

void VoxelLightingConfig::ReachTo(float metres) {
    const auto reach = [this] { return 0.5f * FinestVoxel * static_cast<float>(Resolution << (Levels - 1)); };
    while (Levels < VoxelLighting::kMaxLevels && reach() < metres) ++Levels;
}

int VoxelLighting::Follow(ClusterRenderer& clusters, const glm::vec3& eye, int (&refilled)[kMaxLevels], glm::ivec3 (&carried)[kMaxLevels]) {
    // (SE_GI_CARRY=0: a level filled again is lit anew, all of it at once, for checks.)
    static const bool carry   = [] { const char* v = std::getenv("SE_GI_CARRY"); return !(v && v[0] == '0'); }();
    const int         turn    = FurthestBehind(eye);
    int               refills = 0;
    for (int k = 0; k < config_.Levels; ++k) {
        const float      s   = VoxelSize(k);
        const glm::ivec3 was = centre_[k], at = PlaceFor(k, eye);
        const glm::ivec3 moved = at - was, gone = glm::abs(moved);
        const int        most  = std::max(gone.x, std::max(gone.y, gone.z));
        const bool       known = filled_[k] && most < config_.Resolution / 4;
        if (known && !again_[k] && most == 0) continue;
        if (known && (refills > 0 || k != turn) && most < config_.Resolution / 8) continue;  // (at its next update, but for one about to be too far off)
        const bool keeps = carry && known && !again_[k];
        if (!keeps && !again_[k]) settling_ = config_.SettleFor;
        // (A level lit from nothing is like a lamp switched on: what is round the eye comes first.)
        static const bool hurryFill = NumberAsked("SE_GI_HURRY_FILL", 1) != 0;
        if (hurryFill && !known && k == 0) still_ = 0, freshFor_ = config_.FillFresh, Hurry(eye, config_.MoverReach), changed_.back().Unlit = true;
        centre_[k] = at;
        lowest_[k] = (glm::vec3(at) - static_cast<float>(config_.Resolution / 2)) * s;
        filled_[k] = true, again_[k] = false;
        ++fills_;
        const size_t before = lastClusters_;
        const glm::ivec3 r(config_.Resolution);
        if (!keeps) FillVoxels(clusters, k, glm::ivec3(0), r, false);
        for (int a = 0; a < 3 && keeps; ++a)
            if (moved[a] != 0) FillVoxels(clusters, k, NewFrom(moved, a), NewTo(moved, a), true);
        if (marks_) marks_->Mark("voxels: drawn in");
        if (!keeps) BuildDistance(k, glm::ivec3(0), r);
        for (int a = 0; a < 3 && keeps; ++a)
            if (moved[a] != 0) BuildDistance(k, NewFrom(moved, a), NewTo(moved, a));
        if (marks_) marks_->Mark("voxels: distances");
        if (config_.Bounce) RunBounce(k, 1, bounceKnown_[k] ? was - config_.Resolution / 2 : glm::ivec3(1 << 24));
        if (!keeps) AskAgain(k, glm::ivec3(0), r / 2);
        bounceKnown_[k]   = true;
        bounceFresh_[k]   = 2;  // (its next two turns: the list may have had no room at the first)
        perf::FrameLog::Get().Note("light voxels: level " + std::to_string(k) + " moved, clusters", static_cast<double>(lastClusters_ - before));
        carried[refills]  = keeps ? moved : kNotCarried;
        refilled[refills] = k;
        ++refills;
        lastRefilled_ |= 1 << k;
    }
    return refills;
}

void VoxelLighting::Update(ClusterRenderer& clusters, const glm::vec3& eye, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& given,
                           float preExposure) {
    if (!ready_) return;
    exposureWas_ = exposureWas_ > 0.0f ? exposure_ : preExposure, exposure_ = preExposure;
    sunDir_ = sunDir, sunLight_ = sunLight;
    if (++still_ >= freshFor_) freshFor_ = config_.HurryFresh;
    for (Changed& c : changed_) ++c.Age;
    std::erase_if(changed_, [](const Changed& c) { return c.Age > 64; });  // (twice the longest history)
    settling_ = std::max(settling_ - 1, 0);
    if (clusters.BucketCount() != matCount_) Materials(clusters);
    lastClusters_ = 0;
    lastRefilled_ = 0, lastLit_ = -1, lastLitLevels_ = 0;
    lastPlain_ = 0;
    if (frozen_) {
        bool all = true;
        for (int k = 0; k < config_.Levels; ++k) all = all && filled_[k];
        if (all) { steadyFor_ = 0; return; }
    }
    // The plain meshes that stand still are others than at the last fill: every level again, no more
    // often than every 30 updates (a door swinging does not fill them each frame).
    if (++plainAge_ >= 30 && plainWanted_ != plainSignature_) {
        plainSignature_ = plainWanted_, plainAge_ = 0;
        if (!RefreshPlain(eye)) {
            still_ = 0, parts_.clear();
            for (bool& a : again_) a = true;
        }
    }
    NextParts(eye);
    NoteLamps(given);
    const std::vector<Lamp>& lamps = lampsNow_;
    int        refilled[kMaxLevels];
    glm::ivec3 carried[kMaxLevels];
    const int  refills = Follow(clusters, eye, refilled, carried);
    for (const Box& b : refresh_) Stale(0.5f * (b.lo + b.hi), 0.5f * glm::distance(b.lo, b.hi) + kShadowReach);
    for (const Box& b : refresh_)
        for (int k = 0; k < config_.Levels; ++k) FillPart(clusters, k, b);
    if (refills > 0) MarkMixed(refilled[0]);
    for (const Box& b : refresh_) MarkMixed(0, &b);
    if (marks_ && (refills > 0 || !refresh_.empty())) marks_->Mark("voxels: filled");
    refresh_.clear();
    shade_->Bind();
    shade_->SetFloat("uPre", glowOn_ ? preExposure : 0.0f);
    const glm::vec3 toSun = glm::length(sunDir) > 1e-6f ? glm::normalize(sunDir) : glm::vec3(0.0f, 1.0f, 0.0f);
    for (Hurried& h : hurried_) --h.left;
    std::erase_if(hurried_, [](const Hurried& h) { return h.left <= 0; });
    // (Three updates in four to the level of a lamp that has just changed, the fourth to the next in turn.)
    const int  urgent = HurryLevel();
    const bool first  = urgent >= 0 && ++hurryTurn_ % 4 != 0;
    if (refills == 0) {
        const int level = first ? urgent : NextLevel(nextLight_);
        Light(level, toSun, sunLight, lamps, false);
        lastLit_       = level;
        lastLitLevels_ = 1 << level;
        // While a change is fresh, some bounces more in the same update (SE_GI_HURRY_BOUNCES in all).
        static const int bounces = NumberAsked("SE_GI_HURRY_BOUNCES", config_.HurryBounces);
        const bool       fresh   = first && config_.Bounce && still_ < freshFor_;
        // (What goes on moving has its light nearly right already: SE_GI_HURRY_STEADY bounces.)
        static const int steady = NumberAsked("SE_GI_HURRY_STEADY", config_.HurryBouncesSteady);
        const int        rounds = !fresh ? 1 : steadyFor_ < freshFor_ ? bounces : steady;
        for (int i = 1; i < rounds; ++i) {
            RunBounce(level, 0, glm::ivec3(0));
            TraceBounce();
            bouncesOnly_ = true;
            Light(level, toSun, sunLight, lamps, false);
            bouncesOnly_ = false;
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        }
    } else {
        for (int i = 0; i < refills; ++i) Light(refilled[i], toSun, sunLight, lamps, carried[i] == kNotCarried, carried[i] == kNotCarried ? glm::ivec3(0) : carried[i]);
        lastLitLevels_ = lastRefilled_;
    }
    for (int k = 0; k < config_.Levels; ++k)
        if ((relight_ >> k & 1) && !(lastLitLevels_ >> k & 1)) Light(k, toSun, sunLight, lamps, false), lastLitLevels_ |= 1 << k;
    relight_ = 0;
    perf::FrameLog::Get().Count("voxels: levels filled", refills);
    perf::FrameLog::Get().Count("voxels: levels lit", std::popcount(static_cast<unsigned>(lastLitLevels_)));
    perf::FrameLog::Get().Count("voxels: updates of four times the budget left", settling_);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (config_.Mips) {
        const int r = config_.Resolution;
        down_->Bind();
        BindMarch(*down_, 8);
        glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
        // (only the levels from the finest one lit on: what is under them has not changed)
        int finest = 0;
        while (finest < config_.Levels && !(lastLitLevels_ >> finest & 1)) ++finest;
        for (int k = std::max(finest, 1); k < config_.Levels; ++k) {
            down_->SetInt("uLevel", k);
            down_->Dispatch(r / 4, r / 4, r / 4);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        }
    }
    if (marks_) marks_->Mark("voxels: coarser");
    if (config_.Bounce) {
        const int level = first ? urgent : NextLevel(nextBounce_);
        steadyFor_      = !hurried_.empty() && still_ < freshFor_ ? steadyFor_ + 1 : 0;
        RunBounce(level, 0, glm::ivec3(0));
    }
}

void VoxelLighting::BindMarch(ComputeShader& shader, int unit) const {
    shader.SetInt("uMoverCount", static_cast<int>(movers_.size() / 5));
    if (!movers_.empty()) glUniform4fv(glGetUniformLocation(shader.GetID(), "uMovers"), static_cast<GLsizei>(movers_.size()), &movers_[0].x), glUniform4fv(glGetUniformLocation(shader.GetID(), "uMoversWere"), static_cast<GLsizei>(moversWere_.size()), &moversWere_[0].x);
    shader.SetFloat("uMoverPre", GlowScale());
    BindTexels(shader);
    shader.SetInt("uVoxLevels", config_.Levels);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBoundsBinding, bounds_);
    // (SE_GI_CONE_LEVELS: how many levels cones read their light from.)
    static const int cone = std::max(NumberAsked("SE_GI_CONE_LEVELS", config_.NearLevels), 1);
    shader.SetInt("uVoxWidest", std::min(cone, config_.Levels) - 1);
    for (int k = 0; k < config_.Levels; ++k) shader.SetVec4("uVoxLevel[" + std::to_string(k) + "]", glm::vec4(lowest_[k], VoxelSize(k)));
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, mask_);
    shader.SetInt("uVoxMask", unit);
    // (On a unit of its own, past those the GI's shaders use. SE_GI_VOXEL_SKIP=0: voxel by voxel, for checks.)
    static const bool skip = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP"); return !(v && v[0] == '0'); }();
    static const bool skipNear = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP_NEAR"); return !(v && v[0] == '0'); }();
    glActiveTexture(GL_TEXTURE0 + kDistanceUnit);
    glBindTexture(GL_TEXTURE_3D, dist_);
    shader.SetInt("uVoxDist", kDistanceUnit);
    shader.SetInt("uVoxSkip", skip ? 1 : 0);
    shader.SetInt("uVoxSkipNear", skip && skipNear ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
}

void VoxelLighting::BindNear(ComputeShader& shader, int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, normal_);
    shader.SetInt("uVoxNormal", unit);
    glActiveTexture(GL_TEXTURE0);
}

std::string VoxelLighting::BounceGlsl() { return Glsl("voxel_anchor.glsl") + Glsl("voxel_bounce_read.glsl"); }

void VoxelLighting::BindBounce(ComputeShader& shader, int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, bounceTex_);
    shader.SetInt("uBounce", unit);
    shader.SetInt("uBounceOn", config_.Bounce ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
    for (int k = 0; k < config_.Levels; ++k) {
        const std::string at    = "[" + std::to_string(k) + "]";
        const glm::ivec3  first = centre_[k] - config_.Resolution / 2;
        glUniform4i(glGetUniformLocation(shader.GetID(), ("uBounceFirst" + at).c_str()), first.x, first.y, first.z, 0);
        shader.SetFloat("uBounceScale" + at, bounceExposure_[k] > 0.0f ? exposure_ / bounceExposure_[k] : 1.0f);
    }
}

void VoxelLighting::Bind(ComputeShader& shader, int firstUnit) const {
    BindMarch(shader, firstUnit);
    glActiveTexture(GL_TEXTURE0 + firstUnit + 1);
    glBindTexture(GL_TEXTURE_3D, light_);
    shader.SetInt("uVoxLight", firstUnit + 1);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se::gi
