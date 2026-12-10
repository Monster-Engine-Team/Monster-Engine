#include "engine/renderer/LocalGiPass.h"

#include <algorithm>
#include <cmath>
#include <glad/glad.h>
#include <cstdlib>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

namespace {
constexpr int kCoefW = LocalGiPass::kNx * LocalGiPass::kNz, kCoefH = LocalGiPass::kNy * 2;
constexpr int kReachW = kCoefW * LocalGiPass::kTile, kReachH = kCoefH * LocalGiPass::kTile;
// The furthest a probe measures: a cell's diagonal and three quarters (as the baked probes').
float ReachMax(int level) { return 1.75f * LocalGiPass::kSpacing[level] * std::sqrt(3.0f); }
// How far a probe looks for the surface that sends light back to it each way (both levels): the
// coarse level's reach. At the fine level's own (1.5 m) a probe in a room 4 m across met nothing
// most ways, and the light off the far walls was lost.
float HitMax() { return ReachMax(1); }

// A point of the folded square (0..1 each way) as a direction, as the shaders unfold it.
glm::vec3 OctDir(glm::vec2 e) {
    e = e * 2.0f - 1.0f;
    glm::vec3 v(e.x, e.y, 1.0f - std::abs(e.x) - std::abs(e.y));
    if (v.z < 0.0f) {
        const float x = (1.0f - std::abs(v.y)) * (v.x >= 0.0f ? 1.0f : -1.0f), y = (1.0f - std::abs(v.x)) * (v.y >= 0.0f ? 1.0f : -1.0f);
        v.x = x, v.y = y;
    }
    return glm::normalize(v);
}

// The steradians each texel of a tile covers, measured: each cut into 32 x 32, each of those two
// triangles on the sphere (Van Oosterom and Strackee). The folded square is not even: a texel at
// a corner covers about a third of one at the middle. Returns the sum (4 pi).
float TexelSolids(float* out) {
    constexpr int kTile = LocalGiPass::kTile, kCut = 32;
    auto triangle = [](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
        return 2.0f * std::atan2(std::abs(glm::dot(a, glm::cross(b, c))), 1.0f + glm::dot(a, b) + glm::dot(b, c) + glm::dot(c, a));
    };
    float all = 0.0f;
    for (int ty = 0; ty < kTile; ++ty) {
        for (int tx = 0; tx < kTile; ++tx) {
            double sum = 0.0;
            for (int j = 0; j < kCut; ++j) {
                for (int i = 0; i < kCut; ++i) {
                    const float u0 = (static_cast<float>(tx) + static_cast<float>(i) / kCut) / kTile, u1 = u0 + 1.0f / (kCut * kTile);
                    const float v0 = (static_cast<float>(ty) + static_cast<float>(j) / kCut) / kTile, v1 = v0 + 1.0f / (kCut * kTile);
                    const glm::vec3 a = OctDir({u0, v0}), b = OctDir({u1, v0}), c = OctDir({u1, v1}), d = OctDir({u0, v1});
                    sum += triangle(a, b, c) + triangle(a, c, d);
                }
            }
            out[ty * kTile + tx] = static_cast<float>(sum);
            all += static_cast<float>(sum);
        }
    }
    return all;
}
}  // namespace

void LocalGiPass::Shutdown() {
    for (int i = 0; i < 2; ++i) {
        if (coefFbo_[i]) glDeleteFramebuffers(1, &coefFbo_[i]);
        if (coef_[i]) glDeleteTextures(1, &coef_[i]);
        coefFbo_[i] = coef_[i] = 0;
    }
    if (partsFbo_) glDeleteFramebuffers(1, &partsFbo_);
    if (parts_) glDeleteTextures(1, &parts_);
    partsFbo_ = parts_ = 0;
    if (reachFbo_) glDeleteFramebuffers(1, &reachFbo_);
    if (reachTexture_) glDeleteTextures(1, &reachTexture_);
    if (hitTexture_) glDeleteTextures(1, &hitTexture_);
    if (patchBuffer_) glDeleteBuffers(1, &patchBuffer_);
    if (firstBuffer_) glDeleteBuffers(1, &firstBuffer_);
    firstBuffer_ = 0;
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    reachFbo_ = reachTexture_ = hitTexture_ = patchBuffer_ = vao_ = vbo_ = 0;
    if (firstFbo_) glDeleteFramebuffers(1, &firstFbo_);
    if (firstTexture_) glDeleteTextures(1, &firstTexture_);
    if (openTexture_) glDeleteTextures(1, &openTexture_);
    if (smoothTexture_[0]) glDeleteTextures(2, smoothTexture_);
    if (laterTexture_[0]) glDeleteTextures(2, laterTexture_);
    laterTexture_[0] = laterTexture_[1] = 0;
    if (smoothFbo_) glDeleteFramebuffers(1, &smoothFbo_);
    firstFbo_ = firstTexture_ = openTexture_ = smoothFbo_ = smoothTexture_[0] = smoothTexture_[1] = firstW_ = firstH_ = 0;
    firstReady_ = false;
    reach_.reset();
    gather_.reset();
    sum_.reset();
    first_.reset();
    active_ = history_ = false;
    placed_[0] = placed_[1] = false;
}

bool LocalGiPass::Ensure() {
    if (tried_) return reach_ && gather_;
    tried_  = true;
    reach_  = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_gi_reach.frag");
    gather_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_gi_gather.frag");
    sum_    = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_gi_sum.frag");
    if (!reach_ || reach_->getID() == 0 || !gather_ || gather_->getID() == 0 || !sum_ || sum_->getID() == 0) {
        SE_LOG_ERROR("[LocalGiPass] Failed to load shaders: no bounce of light that moves");
        reach_.reset();
        gather_.reset();
        sum_.reset();
        return false;
    }
    const float quad[] = {-1.0f, 1.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glBindVertexArray(0);

    GLint was = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
    // (Six layers: all the bounced light a colour, then what came after the first bounce.)
    const GLenum three[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3, GL_COLOR_ATTACHMENT4, GL_COLOR_ATTACHMENT5};
    for (int i = 0; i < 3; ++i) {
        // (Two for the probes' light, this frame's and the last; the third for its parts.)
        uint32_t& tex = i < 2 ? coef_[i] : parts_;
        uint32_t& fbo = i < 2 ? coefFbo_[i] : partsFbo_;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA16F, i < 2 ? kCoefW : kCoefW * kSplit, kCoefH, 6, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        for (int layer = 0; layer < 6; ++layer) glFramebufferTextureLayer(GL_FRAMEBUFFER, three[layer], tex, 0, layer);
        glDrawBuffers(6, three);
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glGenTextures(1, &reachTexture_);
    glBindTexture(GL_TEXTURE_2D, reachTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kReachW, kReachH, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // What each texel's middle ray met (local_gi_reach.frag): its colour, how far.
    glGenTextures(1, &hitTexture_);
    glBindTexture(GL_TEXTURE_2D, hitTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kReachW, kReachH, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &reachFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, reachFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, reachTexture_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, hitTexture_, 0);
    glDrawBuffers(2, three);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
    glGenBuffers(1, &patchBuffer_);
    const float all = TexelSolids(solid_);
    SE_LOG_INFO("[LocalGiPass] a reach tile's texels cover {:.4f} sr (4 pi: {:.4f}), the smallest {:.4f}, the largest {:.4f}", all, 4.0f * 3.14159265f, *std::min_element(solid_, solid_ + kTile * kTile),
                *std::max_element(solid_, solid_ + kTile * kTile));
    return true;
}

void LocalGiPass::Draw() const {
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void LocalGiPass::Update(const std::vector<LocalGiPatch>& patches, const glm::vec3& center, float dt, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount,
                         uint32_t stamp) {
    // Dark long enough for the last light to have faded: nothing to do, and nothing read.
    dark_ = patches.empty() ? dark_ + std::max(dt, 0.0f) : 0.0f;
    firstReady_ = false;
    patchCount_ = 0;
    if (patches.empty() && (!active_ || dark_ > 0.6f)) {
        active_ = history_ = false;
        return;
    }
    if (!Ensure()) return;

    // Where the boxes stand: round the centre, moved by whole steps of the world's own grid (the
    // fine one two probes at a time), so a probe is always the same point of the world. The fine
    // box's middle 1.5 m over the feet: its floor then lies 0.75 to 1.75 m below them, a whole
    // cell under the floor one stands on wherever the snap falls (at 2 m over them the floor
    // could fall in the box's outer cell, where its light fades out).
    glm::vec3 origin[2], shift[2];
    bool      moved[2];
    for (int level = 0; level < 2; ++level) {
        const float gap  = kSpacing[level], snap = gap * (level == 0 ? 2.0f : 1.0f);
        const glm::vec3 c = glm::round((center + glm::vec3(0.0f, 1.5f, 0.0f)) / snap) * snap;
        origin[level] = c - 0.5f * gap * glm::vec3(kNx - 1, kNy - 1, kNz - 1);
        moved[level]  = !placed_[level] || glm::length(origin[level] - origin_[level]) > 1e-3f;
        shift[level]  = placed_[level] ? glm::round((origin[level] - origin_[level]) / gap) : glm::vec3(0.0f);
    }
    const bool changed = stamp != stamp_ || occluderCount != stampCount_;
    stamp_ = stamp, stampCount_ = occluderCount;

    GLint was = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    if (occluderCount > 0) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, occluderNodes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, occluderShapes);
    }
    const glm::vec4 origins[2] = {glm::vec4(origin[0], kSpacing[0]), glm::vec4(origin[1], kSpacing[1])};
    const glm::vec4 info(static_cast<float>(kNx), static_cast<float>(kNy), static_cast<float>(kNz), static_cast<float>(kTile));

    // 1. How far each probe sees, for a level whose box moved (or all, when what stands still changed).
    if (moved[0] || moved[1] || changed) {
        glBindFramebuffer(GL_FRAMEBUFFER, reachFbo_);
        reach_->bind();
        reach_->setInt("uOccluderCount", occluderCount);
        reach_->setVec4Array("uGiOrigin", origins, 2);
        reach_->setVec4("uGiInfo", info);
        reach_->setVec4("uGiReachMax", glm::vec4(ReachMax(0), ReachMax(1), HitMax(), 0.0f));
        for (int level = 0; level < 2; ++level) {
            if (!moved[level] && !changed) continue;
            glViewport(0, level * kNy * kTile, kReachW, kNy * kTile);
            Draw();
            ++refreshes_;
        }
    }

    // 2. The light arriving at each probe.
    const int count = std::min(static_cast<int>(patches.size()), kMaxPatches);
    patchCount_     = count;
    held_.assign(patches.begin(), patches.begin() + count);
    static const LocalGiPatch none;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, patchBuffer_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(std::max(count, 1) * sizeof(LocalGiPatch)), count > 0 ? patches.data() : &none, GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, patchBuffer_);
    glBindFramebuffer(GL_FRAMEBUFFER, partsFbo_);
    glViewport(0, 0, kCoefW * kSplit, kCoefH);
    gather_->bind();
    gather_->setInt("uOccluderCount", occluderCount);
    gather_->setInt("uPatchCount", count);
    gather_->setInt("uGiSplit", kSplit);
    gather_->setVec4Array("uGiOrigin", origins, 2);
    gather_->setVec4("uGiInfo", info);
    const glm::vec4 shifts[2] = {glm::vec4(shift[0], 0.0f), glm::vec4(shift[1], 0.0f)};
    // The light after the patches', from what the probes held the frame before: not on the first
    // frame or when what stands still changed (what they held is not true), nor in the dark (the
    // light then fades as fast as it did without).
    const bool feedback = feedback_ && history_ && !changed && count > 0;
    gather_->setInt("uGiFeedback", feedback ? 1 : 0);
    if (feedback) {
        gather_->setInt("uGiOn", 1);
        gather_->setInt("uGiBase", 0);
        gather_->setVec4("uGiReachMax", glm::vec4(ReachMax(0), ReachMax(1), kSurfaceOffset, 0.0f));
        gather_->setVec4Array("uGiShift", shifts, 2);
        gather_->setVec4Array("uGiSolid", reinterpret_cast<const glm::vec4*>(solid_), kTile * kTile / 4);
        glActiveTexture(GL_TEXTURE0 + 32);
        glBindTexture(GL_TEXTURE_2D_ARRAY, coef_[front_]);
        glActiveTexture(GL_TEXTURE0 + 33);
        glBindTexture(GL_TEXTURE_2D, reachTexture_);
        glActiveTexture(GL_TEXTURE0 + 2);
        glBindTexture(GL_TEXTURE_2D, hitTexture_);
    }
    Draw();
    if (feedback) {
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0 + 33);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0 + 32);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glActiveTexture(GL_TEXTURE0);
    }
    // 3. The parts added up, and blended with what the probes held.
    const int back = 1 - front_;
    glBindFramebuffer(GL_FRAMEBUFFER, coefFbo_[back]);
    glViewport(0, 0, kCoefW, kCoefH);
    sum_->bind();
    sum_->setVec4("uGiInfo", info);
    sum_->setInt("uGiSplit", kSplit);
    sum_->setVec4Array("uGiShift", shifts, 2);
    // Over about 60 ms; what stands still having changed, what the probes held is no longer true.
    sum_->setFloat("uGiBlend", history_ && !changed && dt > 0.0f ? 1.0f - std::exp(-dt / 0.06f) : 1.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, coef_[front_]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, parts_);
    Draw();
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    front_ = back;
    for (int level = 0; level < 2; ++level) origin_[level] = origin[level], placed_[level] = true;
    active_ = history_ = true;

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    if (blend) glEnable(GL_BLEND);
    if (cull) glEnable(GL_CULL_FACE);
}

void LocalGiPass::First(uint32_t width, uint32_t height, uint32_t depth, uint32_t normal, const glm::mat4& viewProj, const glm::vec4& proj, const glm::vec3& eye,
                        const std::vector<Blocker>& blockers, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount) {
    firstReady_ = false;
    // (Only with the probes following the light on: without, the patches are every bounce.)
    if (!active_ || !feedback_ || patchCount_ <= 0 || width < 2 || height < 2) return;
    if (!firstTried_) {
        firstTried_ = true;
        first_      = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_gi_first.frag");
        firstBlur_  = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_gi_first_blur.frag");
        if (!first_ || first_->getID() == 0 || !firstBlur_ || firstBlur_->getID() == 0) {
            SE_LOG_ERROR("[LocalGiPass] Failed to load local_gi_first.frag: the first bounce stays with the probes");
            first_.reset();
            firstBlur_.reset();
        }
    }
    if (!first_ || !firstBlur_) return;
    GLint was = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const uint32_t w = width / 4, h = height / 4;  // (at half, 6.7 ms; the shade it draws is soft)
    if (w != firstW_ || h != firstH_ || !firstTexture_) {
        if (!firstFbo_) glGenFramebuffers(1, &firstFbo_);
        if (!smoothFbo_) glGenFramebuffers(1, &smoothFbo_);
        if (firstTexture_) glDeleteTextures(1, &firstTexture_);
        if (openTexture_) glDeleteTextures(1, &openTexture_);
        if (smoothTexture_[0]) glDeleteTextures(2, smoothTexture_);
        if (laterTexture_[0]) glDeleteTextures(2, laterTexture_);
        // (The pass's three targets, then the same three smoothed: local_gi_first_blur.frag.)
        const GLenum trio[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
        uint32_t*    both[6] = {&firstTexture_, &openTexture_, &laterTexture_[0], &smoothTexture_[0], &smoothTexture_[1], &laterTexture_[1]};
        for (int i = 0; i < 6; ++i) {
            if (i == 3) glDrawBuffers(3, trio);
            glBindFramebuffer(GL_FRAMEBUFFER, i < 3 ? firstFbo_ : smoothFbo_);
            glGenTextures(1, both[i]);
            glBindTexture(GL_TEXTURE_2D, *both[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i % 3), GL_TEXTURE_2D, *both[i], 0);
        }
        glDrawBuffers(3, trio);
        firstW_ = w, firstH_ = h;
    }
    fullW_ = width, fullH_ = height;
    const GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, firstFbo_);
    glViewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    // Fewer patches for it, a ray each being its cost: the sixteen strongest as they are, the
    // rest merged where they lie within 0.75 m of one another and face the same way (their light
    // added, their place and face the mean by their light, their area added).
    std::vector<LocalGiPatch> few;
    {
        std::vector<int> order(held_.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
        const auto power = [&](int i) { const glm::vec3& c = held_[static_cast<size_t>(i)].Intensity; return c.x + c.y + c.z; };
        std::sort(order.begin(), order.end(), [&](int a, int b) { return power(a) > power(b); });
        struct Sum {
            glm::vec3 pos{0.0f}, face{0.0f}, light{0.0f};
            float     weight = 0.0f, area = 0.0f, range = 0.0f;
        };
        std::vector<Sum> merged;
        for (size_t k = 0; k < order.size(); ++k) {
            const LocalGiPatch& p = held_[static_cast<size_t>(order[k])];
            if (k < 16) {
                few.push_back(p);
                continue;
            }
            const float w = std::max(power(order[k]), 1e-9f);
            Sum*        to = nullptr;
            for (Sum& m : merged)
                if (glm::distance(m.pos / m.weight, p.Position) < 0.75f && glm::dot(glm::normalize(m.face), p.Normal) > 0.7f) {
                    to = &m;
                    break;
                }
            if (!to) merged.emplace_back(), to = &merged.back();
            to->pos += p.Position * w, to->face += p.Normal * w, to->light += p.Intensity, to->weight += w, to->area += p.Radius2, to->range = std::max(to->range, p.Range);
        }
        for (const Sum& m : merged) {
            LocalGiPatch p;
            p.Position = m.pos / m.weight, p.Normal = glm::normalize(m.face), p.Intensity = m.light, p.Radius2 = m.area, p.Range = m.range;
            few.push_back(p);
        }
    }
    firstCount_ = static_cast<int>(few.size());
    if (!firstBuffer_) glGenBuffers(1, &firstBuffer_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, firstBuffer_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(std::max<size_t>(few.size(), 1) * sizeof(LocalGiPatch)), few.empty() ? nullptr : few.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    first_->bind();
    first_->setInt("uPatchCount", firstCount_);
    first_->setMat4("uInvViewProj", glm::inverse(viewProj));
    first_->setVec4("uProj", proj);
    first_->setVec3("uEye", eye);
    first_->setInt("uOccluderCount", occluderCount);
    const int n = std::min(static_cast<int>(blockers.size()), kMaxBlockers);
    glm::vec4 a[kMaxBlockers], b[kMaxBlockers];
    for (int i = 0; i < n; ++i) a[i] = glm::vec4(blockers[static_cast<size_t>(i)].A, blockers[static_cast<size_t>(i)].Radius), b[i] = glm::vec4(blockers[static_cast<size_t>(i)].B, 0.0f);
    first_->setInt("uBlockerCount", n);
    // A ball round each sixteen of them (the middle of their box, as far as its furthest end).
    constexpr int kRun = 16;
    glm::vec4 bound[kMaxBlockers / kRun];
    for (int run = 0; run * kRun < n; ++run) {
        const int last = std::min((run + 1) * kRun, n);
        glm::vec3 lo(1e9f), hi(-1e9f);
        for (int i = run * kRun; i < last; ++i) {
            const glm::vec3 r(a[i].w);
            lo = glm::min(lo, glm::min(glm::vec3(a[i]), glm::vec3(b[i])) - r), hi = glm::max(hi, glm::max(glm::vec3(a[i]), glm::vec3(b[i])) + r);
        }
        bound[run] = glm::vec4(0.5f * (lo + hi), 0.5f * glm::length(hi - lo));
    }
    if (n > 0) {
        first_->setVec4Array("uBlockerBound", bound, (n + kRun - 1) / kRun);
        first_->setVec4Array("uBlockerA", a, n);
        first_->setVec4Array("uBlockerB", b, n);
    }
    if (occluderCount > 0) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, occluderNodes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, occluderShapes);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, firstBuffer_);
    // (The later bounces too, read from the probes here: local_gi.glsl's uniforms, its second three layers.)
    Bind(*first_, true, true);
    first_->setInt("uGiBase", 3);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, normal);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, depth);
    Draw();
    // Smoothed over the same surface's neighbours.
    glBindFramebuffer(GL_FRAMEBUFFER, smoothFbo_);
    firstBlur_->bind();
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, laterTexture_[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, openTexture_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, firstTexture_);
    Draw();
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    if (blend) glEnable(GL_BLEND);
    if (cull) glEnable(GL_CULL_FACE);
    firstReady_ = true;
}

void LocalGiPass::Bind(const Shader& shader, bool on, bool whole) const {
    const bool lit = on && active_;
    shader.setInt("uGiOn", lit ? 1 : 0);
    const bool first = lit && firstReady_ && !whole;
    shader.setInt("uGiBase", first ? 3 : 0);
    shader.setVec2("uGiFirstTexel", first ? glm::vec2(1.0f / static_cast<float>(fullW_), 1.0f / static_cast<float>(fullH_)) : glm::vec2(0.0f));
    if (first) {
        glActiveTexture(GL_TEXTURE0 + 34);
        glBindTexture(GL_TEXTURE_2D, smoothTexture_[0]);
        glActiveTexture(GL_TEXTURE0 + 35);
        glBindTexture(GL_TEXTURE_2D, smoothTexture_[1]);
        glActiveTexture(GL_TEXTURE0 + 36);
        glBindTexture(GL_TEXTURE_2D, laterTexture_[1]);
        glActiveTexture(GL_TEXTURE0);
    }
    if (!lit) return;
    const glm::vec4 origins[2] = {glm::vec4(origin_[0], kSpacing[0]), glm::vec4(origin_[1], kSpacing[1])};
    shader.setVec4Array("uGiOrigin", origins, 2);
    shader.setVec4("uGiInfo", glm::vec4(static_cast<float>(kNx), static_cast<float>(kNy), static_cast<float>(kNz), static_cast<float>(kTile)));
    shader.setVec4("uGiReachMax", glm::vec4(ReachMax(0), ReachMax(1), kSurfaceOffset, 0.0f));
    glActiveTexture(GL_TEXTURE0 + 32);
    glBindTexture(GL_TEXTURE_2D_ARRAY, coef_[front_]);
    glActiveTexture(GL_TEXTURE0 + 33);
    glBindTexture(GL_TEXTURE_2D, reachTexture_);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se
