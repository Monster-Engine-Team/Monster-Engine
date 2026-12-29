#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/StageDump.h"

#include <algorithm>
#include <string>
#include "engine/renderer/BloomPass.h"
#include "engine/renderer/ColorGradingPass.h"
#include "engine/renderer/FXAAPass.h"
#include "engine/renderer/LensFlare.h"
#include "engine/renderer/PictureMeter.h"
#include "engine/renderer/ScreenBlurPass.h"
#include "engine/renderer/TonemappingPass.h"
#include "engine/Log.h"

#include <imgui.h>

namespace se {

PostProcessPipeline::~PostProcessPipeline() {
    Shutdown();
}

void PostProcessPipeline::Init(uint32_t width, uint32_t height) {
    if (initialized_) {
        SE_LOG_WARN("[PostProcessPipeline] Already initialized");
        return;
    }

    width_ = width;
    height_ = height;

    SE_LOG_INFO("[PostProcessPipeline] Initializing with resolution {}x{}", width, height);

    CreateFramebuffers();
    InitFullscreenQuad();

    for (auto& pass : passes_) {
        pass->Init(width, height);
    }

    initialized_ = true;
    SE_LOG_INFO("[PostProcessPipeline] Initialized with {} passes", passes_.size());
}

void PostProcessPipeline::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("[PostProcessPipeline] Shutting down");

    for (auto& pass : passes_) {
        pass->Shutdown();
    }
    passes_.clear();
    lensFlare_.reset();

    DestroyFramebuffers();

    if (quadVAO_) {
        glDeleteVertexArrays(1, &quadVAO_);
        quadVAO_ = 0;
    }
    if (quadVBO_) {
        glDeleteBuffers(1, &quadVBO_);
        quadVBO_ = 0;
    }

    initialized_ = false;
}

void PostProcessPipeline::Resize(uint32_t width, uint32_t height) {
    if (width == width_ && height == height_) return;
    if (width == 0 || height == 0) return;

    SE_LOG_INFO("[PostProcessPipeline] Resizing to {}x{}", width, height);

    width_ = width;
    height_ = height;

    DestroyFramebuffers();
    CreateFramebuffers();

    for (auto& pass : passes_) {
        pass->Resize(width, height);
    }
}

void PostProcessPipeline::Execute(GLuint sceneTexture, GLuint sceneDepth, GLuint targetFBO,
                                   uint32_t targetWidth, uint32_t targetHeight) {
    if (!initialized_ || passes_.empty()) return;

    GLuint currentInput = sceneTexture;
    int pingPongIndex = 0;

    int enabledPassCount = 0;
    for (const auto& pass : passes_) {
        if (pass->IsEnabled()) enabledPassCount++;
    }

    if (enabledPassCount == 0) {
        currentOutput_ = -1;
        return;
    }

    // (The lens flares judge brightness as the picture will be shown: after the grading's
    // exposure and the tone mapping's.)
    if (auto* bloom = GetPass<BloomPass>())
        if (auto* tone = GetPass<TonemappingPass>()) {
            const TonemappingPass::Applied a = tone->GetApplied();
            auto*       grade = GetPass<ColorGradingPass>();
            const float g     = grade && grade->IsEnabled() ? grade->Exposure() : 1.0f;
            bloom->SetFlareExposure(a.scale * g, a.adapted, a.key, a.minExposure, a.maxExposure);
            flareExposure_ = a, flareExposure_.scale *= g;
        }

    auto* meter = GetPass<PictureMeter>();
    if (meter && !meter->IsEnabled()) meter = nullptr;
    int processedPasses = 0;
    for (size_t i = 0; i < passes_.size(); ++i) {
        auto& pass = passes_[i];
        if (!pass->IsEnabled()) continue;

        // (The scene's light, once: before the grading, or before the tone mapping where there is no grading.)
        if (meter && (dynamic_cast<ColorGradingPass*>(pass.get()) || dynamic_cast<TonemappingPass*>(pass.get()))) {
            MeasureLight(*meter, currentInput);
            meter = nullptr;
        }

        processedPasses++;
        bool isLastPass = (processedPasses == enabledPassCount);

        // Use targetFBO for the last pass (supports external framebuffers like editor viewport)
        GLuint outputFBO = isLastPass ? targetFBO : pingPongFBOs_[pingPongIndex];
        
        // Set correct viewport for output - use target dimensions for last pass if provided
        if (isLastPass && targetWidth > 0 && targetHeight > 0) {
            glViewport(0, 0, targetWidth, targetHeight);
        } else {
            glViewport(0, 0, width_, height_);
        }
        
        auto* bloom = LensFlare::Wanted() ? dynamic_cast<BloomPass*>(pass.get()) : nullptr;
        if (bloom) {
            const bool toTarget = isLastPass && targetWidth > 0 && targetHeight > 0;
            ExecuteBloomWithLens(*bloom, currentInput, outputFBO, toTarget ? glm::ivec2(targetWidth, targetHeight) : glm::ivec2(width_, height_));
        } else {
            pass->Execute(currentInput, outputFBO);
        }
        if (Marks) Marks->Mark(pass->GetName());
        if (!isLastPass && StageDump::Active() && pass->GetName() == std::string("Clouds")) StageDump::Write("clouds", pingPongTextures_[pingPongIndex], GL_TEXTURE_2D, 0, 3);

        if (!isLastPass) {
            currentInput = pingPongTextures_[pingPongIndex];
            currentOutput_ = pingPongIndex;
            pingPongIndex = 1 - pingPongIndex;
        }
    }
}

void PostProcessPipeline::MeasureLight(PictureMeter& meter, GLuint light) {
    auto* tone  = GetPass<TonemappingPass>();
    auto* grade = GetPass<ColorGradingPass>();
    meter.SetExposure(tone ? tone->GetApplied() : TonemappingPass::Applied{}, grade && grade->IsEnabled() ? grade->Exposure() : 1.0f);
    meter.MeasureLight(light);
    if (Marks) Marks->Mark("Picture meter, light");
}

void PostProcessPipeline::ExecuteBloomWithLens(BloomPass& bloom, GLuint picture, GLuint target, glm::ivec2 targetSize) {
    auto&      settings = bloom.GetFlares();
    const bool on       = settings.on;
    settings.on         = false;
    bloom.Execute(picture, target);
    settings.on = on;
    if (!on) return;
    if (!lensFlare_) lensFlare_ = std::make_shared<LensFlare>();
    LensFlare::Inputs in;
    in.sun     = flareSun_;
    in.picture = picture, in.size = {width_, height_};
    in.target = target, in.targetSize = targetSize;
    in.exposure = {flareExposure_.scale, flareExposure_.adapted, flareExposure_.key, flareExposure_.minExposure, flareExposure_.maxExposure};
    in.blades   = std::max(0, bloom.GetFlareAperture());
    in.iris = settings.size, in.intensity = settings.intensity, in.threshold = settings.threshold;
    lensFlare_->Execute(in);
}

void PostProcessPipeline::ExecutePlain(GLuint sceneTexture, GLuint targetFBO, uint32_t targetWidth, uint32_t targetHeight) {
    auto* tone = GetPass<TonemappingPass>();
    if (!tone) return;
    std::vector<bool> enabled;
    for (const auto& pass : passes_) {
        enabled.push_back(pass->IsEnabled());
        const bool kept = dynamic_cast<FXAAPass*>(pass.get()) || dynamic_cast<ScreenBlurPass*>(pass.get()) || dynamic_cast<PictureMeter*>(pass.get());
        pass->SetEnabled(pass.get() == tone || (kept && pass->IsEnabled()));
    }
    const TonemapOperator curve = tone->GetOperator();
    const bool            srgb  = tone->IsOutputSrgb();
    tone->SetOperator(TonemapOperator::PbrNeutral);
    tone->SetOutputSrgb(true);
    tone->SetFixedExposure(1.0f);
    Execute(sceneTexture, 0, targetFBO, targetWidth, targetHeight);
    tone->SetOperator(curve);
    tone->SetOutputSrgb(srgb);
    tone->SetFixedExposure(0.0f);
    for (size_t i = 0; i < passes_.size(); ++i) passes_[i]->SetEnabled(enabled[i]);
}

void PostProcessPipeline::RenderUI() {
    if (ImGui::CollapsingHeader("Post-Process Pipeline")) {
        ImGui::Text("Resolution: %dx%d", width_, height_);
        ImGui::Text("Active Passes: %zu", passes_.size());
        ImGui::Separator();

        for (size_t i = 0; i < passes_.size(); ++i) {
            auto& pass = passes_[i];
            bool enabled = pass->IsEnabled();
            
            if (ImGui::Checkbox(pass->GetName(), &enabled)) {
                pass->SetEnabled(enabled);
            }

            if (enabled) {
                ImGui::Indent();
                pass->RenderUI();
                ImGui::Unindent();
            }
        }
    }
}

void PostProcessPipeline::CreateFramebuffers() {
    for (int i = 0; i < 2; ++i) {
        glGenFramebuffers(1, &pingPongFBOs_[i]);
        glGenTextures(1, &pingPongTextures_[i]);

        glBindTexture(GL_TEXTURE_2D, pingPongTextures_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width_, height_, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, pingPongFBOs_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pingPongTextures_[i], 0);

        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            SE_LOG_ERROR("[PostProcessPipeline] Ping-pong framebuffer {} incomplete", i);
        }
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void PostProcessPipeline::DestroyFramebuffers() {
    for (int i = 0; i < 2; ++i) {
        if (pingPongFBOs_[i]) {
            glDeleteFramebuffers(1, &pingPongFBOs_[i]);
            pingPongFBOs_[i] = 0;
        }
        if (pingPongTextures_[i]) {
            glDeleteTextures(1, &pingPongTextures_[i]);
            pingPongTextures_[i] = 0;
        }
    }
}

void PostProcessPipeline::InitFullscreenQuad() {
    float quadVertices[] = {
        // positions   // texcoords
        -1.0f,  1.0f,  0.0f, 1.0f,
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f, -1.0f,  1.0f, 0.0f,

        -1.0f,  1.0f,  0.0f, 1.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f
    };

    glGenVertexArrays(1, &quadVAO_);
    glGenBuffers(1, &quadVBO_);
    glBindVertexArray(quadVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), &quadVertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);
}

}  // namespace se
