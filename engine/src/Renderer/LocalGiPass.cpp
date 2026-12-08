#include "engine/renderer/LocalGiPass.h"

#include <algorithm>
#include <cmath>
#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

namespace {
constexpr int kCoefW = LocalGiPass::kNx * LocalGiPass::kNz, kCoefH = LocalGiPass::kNy * 2;
constexpr int kReachW = kCoefW * LocalGiPass::kTile, kReachH = kCoefH * LocalGiPass::kTile;
// The furthest a probe measures: a cell's diagonal and three quarters (as the baked probes').
float ReachMax(int level) { return 1.75f * LocalGiPass::kSpacing[level] * std::sqrt(3.0f); }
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
    if (patchBuffer_) glDeleteBuffers(1, &patchBuffer_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    reachFbo_ = reachTexture_ = patchBuffer_ = vao_ = vbo_ = 0;
    reach_.reset();
    gather_.reset();
    sum_.reset();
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
    const GLenum three[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    for (int i = 0; i < 3; ++i) {
        // (Two for the probes' light, this frame's and the last; the third for its parts.)
        uint32_t& tex = i < 2 ? coef_[i] : parts_;
        uint32_t& fbo = i < 2 ? coefFbo_[i] : partsFbo_;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA16F, i < 2 ? kCoefW : kCoefW * kSplit, kCoefH, 3, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        for (int layer = 0; layer < 3; ++layer) glFramebufferTextureLayer(GL_FRAMEBUFFER, three[layer], tex, 0, layer);
        glDrawBuffers(3, three);
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glGenTextures(1, &reachTexture_);
    glBindTexture(GL_TEXTURE_2D, reachTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kReachW, kReachH, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &reachFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, reachFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, reachTexture_, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
    glGenBuffers(1, &patchBuffer_);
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
        reach_->setVec4("uGiReachMax", glm::vec4(ReachMax(0), ReachMax(1), 0.0f, 0.0f));
        for (int level = 0; level < 2; ++level) {
            if (!moved[level] && !changed) continue;
            glViewport(0, level * kNy * kTile, kReachW, kNy * kTile);
            Draw();
            ++refreshes_;
        }
    }

    // 2. The light arriving at each probe.
    const int count = std::min(static_cast<int>(patches.size()), kMaxPatches);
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
    Draw();
    // 3. The parts added up, and blended with what the probes held.
    const int back = 1 - front_;
    glBindFramebuffer(GL_FRAMEBUFFER, coefFbo_[back]);
    glViewport(0, 0, kCoefW, kCoefH);
    sum_->bind();
    sum_->setVec4("uGiInfo", info);
    sum_->setInt("uGiSplit", kSplit);
    const glm::vec4 shifts[2] = {glm::vec4(shift[0], 0.0f), glm::vec4(shift[1], 0.0f)};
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

void LocalGiPass::Bind(const Shader& shader, bool on) const {
    const bool lit = on && active_;
    shader.setInt("uGiOn", lit ? 1 : 0);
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
