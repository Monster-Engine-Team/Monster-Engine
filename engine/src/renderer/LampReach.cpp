#include "engine/renderer/LampReach.h"

#include <glad/glad.h>

#include <algorithm>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

void LampReach::Shutdown() {
    if (texture_) glDeleteTextures(1, &texture_);
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    texture_ = fbo_ = vao_ = vbo_ = 0;
    shader_.reset();
    slots_.clear();
    layerOf_.clear();
    tried_ = false;
}

bool LampReach::Ensure() {
    if (tried_) return shader_ != nullptr;
    tried_  = true;
    shader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/lamp_reach.frag");
    if (!shader_ || shader_->getID() == 0) {
        SE_LOG_ERROR("[LampReach] Failed to load its shader: every lamp's shadow is followed by rays");
        shader_.reset();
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
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, texture_);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RG16F, kSize, kSize, kLamps, 0, GL_RG, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glGenFramebuffers(1, &fbo_);
    slots_.assign(kLamps, {});
    return true;
}

void LampReach::Update(const std::vector<Lamp>& lamps, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount, uint32_t stamp) {
    filled_ = 0;
    layerOf_.assign(lamps.size(), -1);
    if (occluderCount <= 0 || lamps.empty() || !Ensure()) return;
    ++frame_;
    if (stamp != stamp_) {
        for (Slot& s : slots_) s.ready = false;
        stamp_ = stamp;
    }
    // Each lamp's layer, told by where it is: a lamp that moves finds none, and has none until it
    // has stood for a frame.
    std::vector<size_t> fresh;
    for (size_t i = 0; i < lamps.size(); ++i) {
        const Lamp& l = lamps[i];
        if (!l.Wanted) continue;
        int at = -1;
        for (int s = 0; s < kLamps && at < 0; ++s) {
            const Slot& slot = slots_[static_cast<size_t>(s)];
            if (slot.taken && slot.seen != frame_ && slot.position == l.Position && slot.range == l.Range) at = s;
        }
        if (at < 0) {
            fresh.push_back(i);
            continue;
        }
        slots_[static_cast<size_t>(at)].seen = frame_;
        layerOf_[i]                          = at;
    }
    GLint was = 0, viewport[4] = {};
    bool  drawing = false;
    for (size_t i = 0; i < lamps.size(); ++i) {
        if (layerOf_[i] < 0) continue;
        Slot& slot = slots_[static_cast<size_t>(layerOf_[i])];
        if (slot.ready) continue;
        if (++slot.stood < (first_ ? 1 : kStood) || filled_ == kAFrame) {
            layerOf_[i] = -1;
            continue;
        }
        if (!drawing) {
            drawing = true;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
            glViewport(0, 0, kSize, kSize);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, occluderNodes);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, occluderShapes);
            shader_->bind();
            shader_->setInt("uOccluderCount", occluderCount);
            glBindVertexArray(vao_);
        }
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture_, 0, layerOf_[i]);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        shader_->setVec4("uLamp", glm::vec4(slot.position, slot.range));
        glDrawArrays(GL_TRIANGLES, 0, 6);
        slot.ready = true;
        ++filled_;
    }
    if (drawing) {
        glBindVertexArray(0);
        glEnable(GL_DEPTH_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    }
    // The new ones take the layers unseen for longest; filled from the next frame on, if still there.
    for (size_t i : fresh) {
        auto oldest = std::min_element(slots_.begin(), slots_.end(), [](const Slot& a, const Slot& b) { return a.seen < b.seen; });
        if (oldest->seen == frame_) break;
        *oldest = Slot{lamps[i].Position, lamps[i].Range, true, false, frame_};
    }
    first_ = first_ && frame_ < 60;  // (a level's lamps at its start: at once)
}

}  // namespace se
