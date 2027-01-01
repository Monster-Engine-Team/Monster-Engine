#include "engine/renderer/TextureStreaming.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "engine/Log.h"
#include "engine/perf/FrameLog.h"
#include "engine/core/Jobs.h"
#include "engine/gfx/VkGl.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

constexpr int      kStaysSide    = 128;      // px: levels no larger are always there
constexpr int      kUnseenSide   = 256;      // px: what a picture nothing is drawn with keeps
constexpr float    kAhead        = 0.7f;     // of the distance: the level read there is fetched (half a level early)
constexpr float    kBehind       = 0.5f;     // ... and one is let go only when not read even here
constexpr int      kIdleFrames   = 300;
constexpr uint64_t kBytesAFrame  = 16u << 20;
constexpr uint64_t kDefaultPool  = 512u << 20;
constexpr int      kMostBias     = 3;
constexpr float    kFigureReach  = 1.3f;     // m: from a character's middle to a hand held out

std::vector<StreamedPicture*> g_pictures;
TextureStreaming::Totals      g_totals;
uint64_t                      g_pool = 0;  // 0: not asked

uint64_t Pool() {
    if (g_pool == 0) {
        const char* v = std::getenv("SE_TEXTURE_POOL");
        const long  mb = v ? std::atol(v) : 0;
        g_pool = mb > 0 ? static_cast<uint64_t>(mb) << 20 : kDefaultPool;
    }
    return g_pool;
}

}  // namespace

StreamedPicture::StreamedPicture(Reader read) : read_(std::move(read)) { g_pictures.push_back(this); }

StreamedPicture::~StreamedPicture() { std::erase(g_pictures, this); }

int StreamedPicture::FirstAtLoad(const BlockPicture& picture, int last) {
    format_ = picture.format, w_ = picture.w, h_ = picture.h;
    levelBytes_.clear();
    for (const BlockPicture::Level& l : picture.levels) levelBytes_.push_back(static_cast<uint32_t>(l.size));
    last_ = static_cast<int>(levelBytes_.size()) - 1;
    if (last >= 0) last_ = std::min(last_, last);
    first_ = asked_ == kNobody ? 0 : LevelFor(asked_ * kAhead);
    return first_;
}

int StreamedPicture::LevelFor(float uvPerPixel) const {
    int stays = 0;
    while ((std::max(w_, h_) >> stays) > kStaysSide) ++stays;
    const float texels = uvPerPixel * static_cast<float>(std::min(w_, h_));
    const int   level  = texels > 1.0f ? static_cast<int>(std::min(std::log2(texels), 30.0f)) : 0;
    return std::min({level, stays, last_});
}

uint64_t StreamedPicture::Bytes(int first) const {
    uint64_t sum = 0;
    for (size_t l = static_cast<size_t>(first); l < levelBytes_.size(); ++l) sum += levelBytes_[l];
    return sum;
}

void StreamedPicture::StartReading() {
    reading_ = std::make_shared<Reading>();
    LoadJobs().Submit([into = reading_, read = read_] {
        try {
            into->picture = read();
        } catch (...) {
            into->picture = {};  // (out of memory: Send gives it up)
        }
        into->done.store(true, std::memory_order_release);
        into->done.notify_all();
    });
}

// What was read, once it is (waits for it), from level `first` on. Not the picture it was: it stays as it is from now on.
void StreamedPicture::Send(int first) {
    if (!reading_->done.load(std::memory_order_acquire)) {
        SE_FRAME_SCOPE("wait: streamed mip data");
        reading_->done.wait(false, std::memory_order_acquire);
    }
    const std::shared_ptr<Reading> read    = std::exchange(reading_, nullptr);
    const BlockPicture&            picture = read->picture;
    idle_ = 0;
    if (picture.levels.size() != levelBytes_.size() || picture.format != format_ || picture.w != w_ || picture.h != h_) {
        SE_LOG_WARN("Texture streaming: a {} x {} picture could not be read again; it keeps the levels it has", w_, h_);
        texture_ = 0;
        return;
    }
    GLint bound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, texture_);
    const bool    blocks = format_ != BlockFormat::None;
    const GLenum  format = blocks ? GlBlockFormat(format_) : GL_RGBA8;
    const GLsizei count  = static_cast<GLsizei>(levelBytes_.size()) - first;
    glTexStorage2D(GL_TEXTURE_2D, count, format, std::max(w_ >> first, 1), std::max(h_ >> first, 1));
    for (GLsizei l = 0; l < count; ++l) {
        const BlockPicture::Level& from = picture.levels[static_cast<size_t>(first + l)];
        const GLsizei              w = std::max(w_ >> (first + l), 1), h = std::max(h_ >> (first + l), 1);
        if (blocks) glCompressedTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, w, h, format, static_cast<GLsizei>(from.size), from.data);
        else glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, from.data);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, last_ - first);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
    ++(first < first_ ? g_totals.grown : g_totals.shrunk);
    g_totals.sent += Bytes(first);
    first_ = first;
}

bool TextureStreaming::Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SE_TEXTURE_STREAM");
        return (!v || v[0] != '0') && DiskCache::GetMode() == DiskCache::Mode::On;
    }();
    return on && vkgl::Active();
}

void TextureStreaming::SetPool(uint64_t bytes) { g_pool = bytes; }

TextureStreaming::Totals TextureStreaming::Now() {
    Totals now   = g_totals;
    now.pictures = static_cast<uint32_t>(g_pictures.size());
    for (const StreamedPicture* p : g_pictures) now.released += p->Released();
    return now;
}

// The levels taken off everything for what is asked to fit the pool. One comes back only when it fits with room to spare.
int TextureStreaming::BiasFor(uint64_t pool) {
    for (int bias = 0; bias < kMostBias; ++bias) {
        uint64_t bytes = 0;
        for (const StreamedPicture* p : g_pictures)
            if (p->texture_ != 0) bytes += p->Bytes(p->managed_ ? std::min(p->LevelFor(p->asked_ * kAhead) + bias, p->last_) : p->first_);
        if (bytes <= (bias < g_totals.bias ? pool - pool / 8 : pool)) return bias;
    }
    return kMostBias;
}

// True: this frame cannot be drawn before it is sent.
bool TextureStreaming::Step(StreamedPicture& p, int bias, bool crowded, uint64_t& left) {
    const auto level  = [&](float uvPerPixel) { return std::min(p.LevelFor(uvPerPixel) + bias, p.last_); };
    const bool seen   = p.asked_ != StreamedPicture::kNobody;
    int        unseen = 0;
    while ((std::max(p.w_, p.h_) >> unseen) > kUnseenSide) ++unseen;
    const int want = seen ? level(p.asked_ * kAhead) : std::min(std::max(unseen, p.first_), p.last_);
    if (seen && level(p.asked_) < p.first_) {  // this frame would show it missing
        if (!p.reading_) p.StartReading();
        return true;
    }
    const int keep = seen ? level(p.asked_ * kBehind) : want;
    p.idle_        = keep > p.first_ ? p.idle_ + 1 : 0;
    const bool grow = want < p.first_, shrink = keep > p.first_ && (crowded || p.idle_ > kIdleFrames);
    if (!grow && !shrink) p.reading_.reset();
    else if (!p.reading_) p.StartReading();
    else if (p.reading_->done.load(std::memory_order_acquire) && left > 0) {
        left -= std::min(left, p.Bytes(grow ? want : keep));
        p.Send(grow ? want : keep);
    }
    return false;
}

void TextureStreaming::Update() {
    if (!Enabled()) return;
    uint64_t resident = 0, left = kBytesAFrame;
    for (StreamedPicture* p : g_pictures) {
        p->managed_ = p->managed_ || p->asked_ != StreamedPicture::kNobody;
        if (p->texture_ != 0) resident += p->Bytes(p->first_);
    }
    g_totals.bias = BiasFor(Pool());
    std::vector<StreamedPicture*> atOnce;  // (all being read before the first is waited for)
    for (StreamedPicture* p : g_pictures)
        if (p->texture_ != 0 && p->managed_ && Step(*p, g_totals.bias, resident > Pool(), left)) atOnce.push_back(p);
    for (StreamedPicture* p : atOnce) p->Send(std::min(p->LevelFor(p->asked_ * kAhead) + g_totals.bias, p->last_));
    g_totals.atOnce += static_cast<uint32_t>(atOnce.size());
    for (StreamedPicture* p : g_pictures) p->asked_ = StreamedPicture::kNobody;
}

void TextureWants::BeginFrame(const glm::vec3& eye, const glm::mat4& projection, int pictureHeight) {
    on_     = TextureStreaming::Enabled();
    eye_    = eye;
    spread_ = projection[3][3] == 0.0f && pictureHeight > 0 ? 2.0f / (std::abs(projection[1][1]) * static_cast<float>(pictureHeight)) : 0.0f;
}

// From the eye to the mesh's box (0 inside it).
float TextureWants::Distance(const VertexArray& mesh, const glm::mat4& world, float scale) const {
    const glm::vec3 lo = mesh.LocalBoundsMin(), hi = mesh.LocalBoundsMax();
    const glm::vec3 centre(world * glm::vec4(0.5f * (lo + hi), 1.0f));
    const float     radius = 0.5f * glm::length(hi - lo) * scale, away = glm::length(eye_ - centre) - radius;
    if (away > radius) return away;  // (as good as the box's from there)
    const glm::vec3 at = glm::inverse(world) * glm::vec4(eye_, 1.0f);
    return glm::length(glm::mat3(world) * (at - glm::clamp(at, lo, hi)));
}

void TextureWants::Ask(VertexArray& mesh, const TextureMaterial* look, const glm::mat4* worlds, size_t copies) const {
    if (!on_ || !look || !look->HasAnyTexture()) return;
    AskAll(*look, Wanted(mesh, worlds, copies));
}

float TextureWants::Least(VertexArray& mesh, const glm::vec4& sphere, float scale) const {
    const float density = mesh.HasLocalBounds() ? mesh.UvPerUnit() : 0.0f;
    return std::max(density, 0.0f) / scale * spread_ * std::max(glm::length(eye_ - glm::vec3(sphere)) - sphere.w, 0.0f);
}

float TextureWants::Wanted(VertexArray& mesh, const glm::mat4* worlds, size_t copies) const {
    const float density = mesh.HasLocalBounds() ? mesh.UvPerUnit() : 0.0f;
    float       wanted  = std::numeric_limits<float>::max();
    for (size_t i = 0; i < copies && wanted > 0.0f; ++i) {
        const glm::mat3 basis(worlds[i]);
        const float     scale = std::max({glm::length(basis[0]), glm::length(basis[1]), glm::length(basis[2]), 1e-6f});
        wanted = std::min(wanted, density <= 0.0f ? 0.0f : density / scale * spread_ * Distance(mesh, worlds[i], scale));
    }
    return wanted;
}

void TextureWants::AskFigure(const TextureMaterial* look, float uvPerMetre, const glm::vec3& feet) const {
    if (!on_ || !look || !look->HasAnyTexture()) return;
    const float away = glm::distance(eye_, feet + glm::vec3(0.0f, 1.0f, 0.0f)) - kFigureReach;
    AskAll(*look, uvPerMetre * spread_ * std::max(away, 0.0f));
}

void TextureWants::AskAll(const TextureMaterial& look, float uvPerPixel) {
    for (const std::shared_ptr<Texture>* map :
         {&look.Albedo, &look.Normal, &look.Specular, &look.AO, &look.Emissive, &look.Roughness, &look.Metallic, &look.Packed})
        if (*map) (*map)->Ask(uvPerPixel);
}

}  // namespace se
