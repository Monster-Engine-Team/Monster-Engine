#include "engine/renderer/GBufferPass.h"
#include "engine/Log.h"

#include <glad/glad.h>

namespace se {

GBufferPass::GBufferPass() = default;

GBufferPass::~GBufferPass() {
    Shutdown();
}

void GBufferPass::Init(int width, int height) {
    if (initialized_) {
        SE_LOG_WARN("GBufferPass already initialized");
        return;
    }
    
    SE_LOG_INFO("Initializing GBufferPass ({}x{})", width, height);
    
    width_ = width;
    height_ = height;
    
    CreateResources();
    initialized_ = true;
}

void GBufferPass::Shutdown() {
    if (!initialized_) return;
    
    SE_LOG_INFO("Shutting down GBufferPass");
    DestroyResources();
    initialized_ = false;
}

void GBufferPass::Resize(int width, int height) {
    if (width_ == width && height_ == height) return;
    if (width <= 0 || height <= 0) return;
    
    SE_LOG_INFO("Resizing GBufferPass to {}x{}", width, height);
    
    width_ = width;
    height_ = height;
    
    DestroyResources();
    CreateResources();
}

// A target the size of the picture, on the bound framebuffer.
uint32_t GBufferPass::MakeTarget(uint32_t attachment, uint32_t format, uint32_t filter) const {
    const bool depth = attachment == GL_DEPTH_ATTACHMENT;
    uint32_t   made  = 0;
    glGenTextures(1, &made);
    glBindTexture(GL_TEXTURE_2D, made);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), width_, height_, 0, depth ? GL_DEPTH_COMPONENT : GL_RGBA, format == GL_RGBA8 ? GL_UNSIGNED_BYTE : GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, made, 0);
    return made;
}

void GBufferPass::CreateResources() {
    SE_LOG_INFO("Creating GBuffer resources ({}x{})", width_, height_);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    normalTex_ = MakeTarget(GL_COLOR_ATTACHMENT1, GL_RGBA16F, GL_NEAREST);
    albedoTex_ = MakeTarget(GL_COLOR_ATTACHMENT2, GL_RGBA8, GL_LINEAR);
    movedTex_  = MakeTarget(GL_COLOR_ATTACHMENT4, GL_RGBA16F, GL_NEAREST);
    depthTex_  = MakeTarget(GL_DEPTH_ATTACHMENT, GL_DEPTH_COMPONENT24, GL_NEAREST);
    if (!lean_) MakeWide();
    SetDrawBuffers(false);

    // Check completeness
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        SE_LOG_ERROR("GBuffer framebuffer incomplete, status: 0x{:X}", status);
    } else {
        SE_LOG_INFO("GBuffer framebuffer created successfully");
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// What a lean one goes without: made for the first frame that is not.
void GBufferPass::MakeWide() {
    positionTex_ = MakeTarget(GL_COLOR_ATTACHMENT0, GL_RGBA16F, GL_NEAREST);
    emissiveTex_ = MakeTarget(GL_COLOR_ATTACHMENT3, GL_RGBA16F, GL_LINEAR);
}

void GBufferPass::DestroyResources() {
    if (positionTex_) { glDeleteTextures(1, &positionTex_); positionTex_ = 0; }
    if (normalTex_) { glDeleteTextures(1, &normalTex_); normalTex_ = 0; }
    if (albedoTex_) { glDeleteTextures(1, &albedoTex_); albedoTex_ = 0; }
    if (emissiveTex_) { glDeleteTextures(1, &emissiveTex_); emissiveTex_ = 0; }
    if (movedTex_) { glDeleteTextures(1, &movedTex_); movedTex_ = 0; }
    if (surfaceTex_) { glDeleteTextures(1, &surfaceTex_); surfaceTex_ = 0; }
    if (depthTex_) { glDeleteTextures(1, &depthTex_); depthTex_ = 0; }
    if (fbo_) { glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
}

void GBufferPass::Bind() {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, width_, height_);
    if (!lean_ && !positionTex_) MakeWide();

    // Need to set draw buffers each time we bind (state may have been changed by other FBOs)
    SetDrawBuffers(false);
}

void GBufferPass::SetDrawBuffers(bool surface) {
    const GLenum attachments[6] = {
        lean_ ? GLenum(GL_NONE) : GLenum(GL_COLOR_ATTACHMENT0),
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
        lean_ ? GLenum(GL_NONE) : GLenum(GL_COLOR_ATTACHMENT3),
        GL_COLOR_ATTACHMENT4,
        GL_COLOR_ATTACHMENT5
    };
    glDrawBuffers(surface ? 6 : 5, attachments);
}

void GBufferPass::SetKeepSurface(bool keep) {
    if (keep && !surfaceTex_) {
        glGenTextures(1, &surfaceTex_);
        glBindTexture(GL_TEXTURE_2D, surfaceTex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32UI, width_, height_, 0, GL_RGBA_INTEGER, GL_UNSIGNED_INT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT5, GL_TEXTURE_2D, surfaceTex_, 0);
    }
    SetDrawBuffers(keep);
}

void GBufferPass::Unbind() {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void GBufferPass::Clear() {
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

}  // namespace se
