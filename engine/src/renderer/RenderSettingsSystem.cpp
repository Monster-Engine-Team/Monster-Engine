#include "engine/renderer/RenderSettingsSystem.h"

#include "engine/Log.h"
#include "engine/renderer/BloomPass.h"
#include "engine/renderer/ColorGradingPass.h"
#include "engine/renderer/FXAAPass.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/SceneRenderer.h"

namespace se {

void RenderSettingsSystem::Init(SceneRenderer* renderer) {
    renderer_    = renderer;
    initialized_ = renderer_ != nullptr;
    SyncFromRenderer();
}

void RenderSettingsSystem::Shutdown() {
    renderer_    = nullptr;
    initialized_ = false;
    dirty_       = false;
}

void RenderSettingsSystem::SyncFromRenderer() {
    if (!renderer_) return;

    settings_.shadowingEnabled      = renderer_->IsShadowsEnabled();
    settings_.postProcessingEnabled = renderer_->IsPostProcessEnabled();
    settings_.frustumCullingEnabled = renderer_->IsFrustumCullingEnabled();
    settings_.aoOptions.enabled     = renderer_->IsSSAOEnabled();
    settings_.ssrOptions.enabled    = renderer_->GetScreenReflections();
    fogDensity_                     = renderer_->GetHeightFogDensity();
    settings_.fogOptions.enabled    = fogDensity_ > 0.0f;

    if (PostProcessPipeline* pipeline = renderer_->GetPostProcessPipeline()) {
        if (auto* bloom = pipeline->GetPass<BloomPass>()) settings_.bloomOptions.enabled = bloom->IsEnabled();
        if (auto* fxaa = pipeline->GetPass<FXAAPass>()) settings_.antiAliasing = fxaa->IsEnabled() ? 1 : 0;
        if (auto* grading = pipeline->GetPass<ColorGradingPass>()) {
            vignetteIntensity_                = grading->VignetteIntensity();
            settings_.vignetteOptions.enabled = vignetteIntensity_ > 0.0f;
        }
    }

    applied_ = settings_;
    dirty_   = false;
}

void RenderSettingsSystem::Apply() {
    if (!renderer_) return;
    const RenderSettingsState& want = settings_;
    const RenderSettingsState& was  = applied_;

    if (want.shadowingEnabled != was.shadowingEnabled) {
        renderer_->SetShadowsEnabled(want.shadowingEnabled);
        renderer_->SetSpotShadowsEnabled(want.shadowingEnabled);
    }
    if (want.postProcessingEnabled != was.postProcessingEnabled) {
        renderer_->SetPostProcessEnabled(want.postProcessingEnabled);
    }
    if (want.frustumCullingEnabled != was.frustumCullingEnabled) {
        renderer_->SetFrustumCullingEnabled(want.frustumCullingEnabled);
    }
    if (want.aoOptions.enabled != was.aoOptions.enabled) {
        renderer_->SetSSAOEnabled(want.aoOptions.enabled);
    }
    if (want.ssrOptions.enabled != was.ssrOptions.enabled) {
        renderer_->SetScreenReflections(want.ssrOptions.enabled);
    }
    if (want.fogOptions.enabled != was.fogOptions.enabled) {
        if (!want.fogOptions.enabled) fogDensity_ = renderer_->GetHeightFogDensity();
        // Switching fog on with no density ever set gives a light haze rather than nothing.
        const float density = fogDensity_ > 0.0f ? fogDensity_ : 0.002f;
        renderer_->SetHeightFogDensity(want.fogOptions.enabled ? density : 0.0f);
    }
    if (want.frontFaceWindingInverted != was.frontFaceWindingInverted) {
        SE_LOG_WARN("r_frontface: the OpenGL renderer keeps counter-clockwise front faces");
    }

    if (PostProcessPipeline* pipeline = renderer_->GetPostProcessPipeline()) {
        if (want.bloomOptions.enabled != was.bloomOptions.enabled) {
            if (auto* bloom = pipeline->GetPass<BloomPass>()) bloom->SetEnabled(want.bloomOptions.enabled);
        }
        if (want.antiAliasing != was.antiAliasing) {
            if (auto* fxaa = pipeline->GetPass<FXAAPass>()) fxaa->SetEnabled(want.antiAliasing > 0);
        }
        if (want.vignetteOptions.enabled != was.vignetteOptions.enabled) {
            if (auto* grading = pipeline->GetPass<ColorGradingPass>()) {
                if (!want.vignetteOptions.enabled) vignetteIntensity_ = grading->VignetteIntensity();
                const float intensity = vignetteIntensity_ > 0.0f ? vignetteIntensity_ : 0.5f;
                grading->VignetteIntensity() = want.vignetteOptions.enabled ? intensity : 0.0f;
            }
        }
    }

    applied_ = settings_;
    dirty_   = false;
}

}  // namespace se
