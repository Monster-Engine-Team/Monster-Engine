// SceneRenderer's end of a frame: what is seen through, the particles, the picture resolved over time and kept for the
// next frame, and the passes of the lens with what each needs of the frame.
#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "engine/gfx/VkGl.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/renderer/BloomPass.h"
#include "engine/renderer/CascadedShadowMap.h"
#include "engine/renderer/GBufferPass.h"
#include "engine/renderer/LensPass.h"
#include "engine/renderer/SSAOPass.h"
#include "engine/renderer/SSGIPass.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/StageDump.h"
#include "engine/renderer/SunReach.h"
#include "engine/renderer/TemporalResolve.h"
#include "engine/renderer/TemporalUpscale.h"
#include "engine/renderer/TonemappingPass.h"
#include "engine/renderer/VolumetricPass.h"
#include "engine/renderer/gi/AirLight.h"
#include "engine/renderer/gi/FogGiVolume.h"

namespace se {

namespace {

// The units the frame's passes share, empty for the next frame.
void UnbindFrameTextures() {
    for (int i = 0; i < 8; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace

void SceneRenderer::FinishFrame() {
    SE_PROFILE_SCOPE("SceneRenderer::FinishFrame");
    if (unlit_) return FinishUnlitFrame();
    afterSpan_.Begin(stats_.AfterGpuMs);
    giMarks_.Mark("after: what came before");
    glassSpan_.Begin(stats_.GlassGpuMs);
    RenderGlass();
    glassSpan_.End();
    giMarks_.Mark("after: glass");
    RenderParticlePass();
    giMarks_.Mark("after: particles");
    if (StageDump::Active()) StageDump::Write("scene_hdr", hdrColorTexture_, GL_TEXTURE_2D, 0, 3);

    bool usePostProcess = postProcessEnabled_ && postProcessPipeline_ &&
                          postProcessPipeline_->IsInitialized() && hdrFBO_ != 0;

    if (usePostProcess) {
        // Unbind HDR framebuffer (post-process reads from it)
        glBindFramebuffer(GL_FRAMEBUFFER, originalFBO_);
        glViewport(storedViewport_[0], storedViewport_[1], storedViewport_[2], storedViewport_[3]);

        SetUpOcclusion();
        SetUpLens();
        SetUpClouds();
        SetUpAir();

        ResolvePicture();
        if (StageDump::Active()) StageDump::Write("resolved_hdr", picture_, GL_TEXTURE_2D, 0, 3);
        giMarks_.Mark("after: taa");

        KeepPicture();
        giMarks_.Mark("after: history copy");

        ShowProbeView();

        history_.ShowLevels(false);
        RunPost(picture_, screenProbeReady_ && screenProbes_ ? screenProbes_->Config().DebugView : 0, static_cast<uint32_t>(originalFBO_), storedViewport_[2], storedViewport_[3]);
        history_.ShowLevels(true);

        UnbindFrameTextures();
    }
    afterSpan_.End();
}

// The screen-space occlusion reads the G-buffer, where there is one.
void SceneRenderer::SetUpOcclusion() {
    auto* ssaoPass = postProcessPipeline_->GetPass<SSAOPass>();
    if (ssaoPass && gbuffer_ && gbuffer_->IsInitialized()) {
        ssaoPass->SetDepthTexture(gbuffer_->GetDepthTexture());
        ssaoPass->SetNormalTexture(gbuffer_->GetNormalTexture());
        ssaoPass->SetProjectionMatrix(sceneData_.ProjectionMatrix);
        ssaoPass->SetViewMatrix(sceneData_.ViewMatrix);
    }
}

// The sea seen from inside, the lens and the shutter (LensPass.h): off unless asked for.
void SceneRenderer::SetUpLens() {
    const bool    depthThere = gbuffer_ && gbuffer_->IsInitialized() && Lit();
    const Matrix4 viewProj   = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
    if (auto* sea = postProcessPipeline_->GetPass<UnderwaterPass>()) {
        sea->SetEnabled(depthThere && underwater_.Enabled);
        if (sea->IsEnabled()) {
            sea->Depth()       = gbuffer_->GetDepthTexture();
            sea->InvViewProj() = glm::inverse(viewProj);
            sea->Settings()    = underwater_;
            sea->CameraPos()   = sceneData_.CameraPosition;
            sea->ToSun()       = -sceneData_.directional_light.Direction;
            sea->SunLight()    = sceneData_.directional_light.Color * (sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f);
            sea->Time()        = shadingTime_;
        }
    }
    if (auto* focus = postProcessPipeline_->GetPass<DepthOfFieldPass>()) {
        focus->SetEnabled(depthThere && dofMaxBlur_ > 0.0f);
        if (focus->IsEnabled()) {
            focus->Depth()   = gbuffer_->GetDepthTexture();
            focus->Proj()    = Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], 0.0f, 0.0f);
            focus->Focus()   = dofFocus_;
            focus->Range()   = dofRange_;
            focus->MaxBlur() = dofMaxBlur_;
            focus->NearShare() = dofNearShare_;
        }
    }
    if (auto* smear = postProcessPipeline_->GetPass<MotionBlurPass>()) {
        smear->SetEnabled(depthThere && motionShutter_ > 0.0f && lensPrevValid_);
        if (smear->IsEnabled()) {
            smear->Depth()        = gbuffer_->GetDepthTexture();
            smear->InvViewProj()  = glm::inverse(viewProj);
            smear->PrevViewProj() = lensPrevViewProj_;
            smear->Shutter()      = motionShutter_;
            smear->KeepCentre()   = motionKeepCentre_;
        }
    }
    lensPrevViewProj_ = viewProj;
    lensPrevValid_    = true;
}

void SceneRenderer::SetUpClouds() {
    auto* clouds = postProcessPipeline_->GetPass<CloudPass>();
    if (!clouds) return;
    const bool on = clouds_.Enabled && gbuffer_ && gbuffer_->IsInitialized() && Lit();
    clouds->SetEnabled(on);
    if (!on) clouds->ClearShade();
    cloudShade_ = clouds->ShadeMap();  // what the next frame's surfaces read
    if (on) {
        clouds->Resize(screenWidth_, screenHeight_);  // (half of what the scene is drawn with, not of what is shown)
        clouds->Settings()  = clouds_;
        CloudPass::Frame& f = clouds->FrameData();
        f.DepthTexture      = gbuffer_->GetDepthTexture();
        f.InvViewProj       = glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
        f.CameraPos         = sceneData_.CameraPosition;
        f.ToSun             = glm::normalize(-sceneData_.directional_light.Direction);
        f.SunLight          = sceneData_.directional_light.Color * (sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f);
        f.SkyCubemap        = iblData_.HasCubemaps() ? iblData_.PrefilteredCubemap : 0;
        f.SkyLod            = static_cast<float>(std::max(iblData_.PrefilteredMipLevels - 1, 0));
        f.SkyGain           = iblGiven_.SkyIntensity;  // (the sky as the skybox draws it: how dim, not how bright)
        const AtmospherePass* air = postProcessPipeline_->GetPass<AtmospherePass>();
        f.Atmosphere = air && atmosphere_.Enabled && air->Ready() ? air : nullptr;
    }
}

// The light scattered by the air: on while the air has a density, fed with this frame's depth, sun, shadow cascades and lamps.
void SceneRenderer::SetUpAir() {
    auto* air = postProcessPipeline_->GetPass<VolumetricPass>();
    if (!air) return;
    const bool on = (volumetricDensity_ > 0.0f || fogDensity_ > 0.0f || dust_ > 0.0f) && gbuffer_ && gbuffer_->IsInitialized() && Lit();
    air->SetEnabled(on);
    // Under the planet's air the sky already holds the haze out to space: this pass lays
    // only its near air over it, and the same over the clouds (which come after it).
    AtmospherePass*       planet = postProcessPipeline_->GetPass<AtmospherePass>();
    const bool            atm    = planet && atmosphere_.Enabled && planet->Ready();
    air->SkyNear()               = atm;
    if (planet) {
        auto& frame = planet->FrameData();
        frame.FogVolume = on && fogGiReady_ && fogGi_ && screenProbeGi_ && !fogGi_->Config().RadianceCache
                              ? fogGi_->GetAmbientTexture() : 0;
        if (frame.FogVolume) frame.FogRange = fogGi_->Range();
    }
    if (auto* clouds = postProcessPipeline_->GetPass<CloudPass>()) clouds->FrameData().LocalAir = on && atm ? air : nullptr;
    if (!on) return;
    air->Resize(screenWidth_, screenHeight_);  // (as the clouds)
    VolumetricPass::Frame& f = air->FrameData();
    f.DepthTexture = gbuffer_->GetDepthTexture();
    f.InvViewProj  = glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
    f.View         = sceneData_.ViewMatrix;
    f.CameraPos    = sceneData_.CameraPosition;
    f.ToSun        = -sceneData_.directional_light.Direction;
    f.SunColor     = sceneData_.directional_light.Color;
    f.SunIntensity = sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f;
    FillAirSun(f);
    FillAirLamps(f);
    f.FogGi            = fogGiReady_ && fogGi_ && screenProbeGi_ ? fogGi_->GetAmbientTexture() : 0;
    f.FogGiDirectional = f.FogGi ? fogGi_->GetDirectionalTexture() : 0;
    if (f.FogGi) f.FogGiViewProj = fogGi_->ViewProj(), f.FogGiRange = fogGi_->Range();
    f.NewAir           = gi::AirLight::Asked();
    f.Air              = airLightReady_ && airLight_ && screenProbeGi_ ? airLight_->Get() : gi::AirLight::Volume{};
    air->Density()     = volumetricDensity_;
    air->Ambient()     = volumetricAmbient_;
    air->FogDensity()  = fogDensity_;
    air->FogFalloff()  = fogFalloff_;
    air->FogBase()     = fogBase_;
    air->FarDistance() = fogFar_;
    air->Dust()        = dust_;
    f.OccluderNodes    = occluderNodes_;
    f.OccluderShapes   = occluderShapes_;
    f.OccluderCount    = occluderCount_;
}

void SceneRenderer::FillAirSun(VolumetricPass::Frame& f) const {
    f.UseCSM = sceneData_.ShadowsEnabled && csmEnabled_ && csm_ && csm_->IsInitialized();
    // (The clouds' shade, in the air as on the ground: the last frame's maps.)
    f.CloudShade   = cloudShade_;
    f.CloudShadeOn = cloudShade_.Texture != 0 && clouds_.Enabled && clouds_.Shadows;
    f.CascadeArray = f.UseCSM ? csm_->GetTextureArray() : 0;
    f.CascadeCount = NEAR_CASCADES;
    for (int i = 0; i < NEAR_CASCADES && f.UseCSM; ++i) {
        f.Sun                = sunReach_.get();
        f.CascadeMatrices[i] = csm_->GetCascadeMatrix(i);
        f.CascadeSplits[i]   = csm_->GetCascadeSplit(i);
    }
}

void SceneRenderer::FillAirLamps(VolumetricPass::Frame& f) const {
    f.LightCount = static_cast<int>(std::min<size_t>(pointLights_.size(), VolumetricPass::kMaxLights));
    for (int i = 0; i < f.LightCount; ++i) {
        const LampRows rows  = LampForShaders(static_cast<size_t>(i));
        const float    share = pointLights_[static_cast<size_t>(i)].Volumetric;
        f.LightPosRange[i]   = rows.PosRange;
        f.LightColor[i]      = Vector4(Vector3(rows.Color), rows.Color.w * share);
        f.LightDirCone[i]    = rows.DirCone;
        f.LightExtra[i]      = Vector4(rows.Extra.x, 0.0f, rows.Extra.z, rows.Extra.w);
    }
    f.SpotShadowArray = spotShadowArray_;
    f.SpotShadowCount = spotShadowCount_;
    for (int i = 0; i < spotShadowCount_ && i < 8; ++i) f.SpotShadowMatrices[i] = spotShadowMatrix_[i];
}

// The finest level of one picture into another's of the same size.
void SceneRenderer::CopyPicture(uint32_t from, uint32_t to) const {
    glCopyImageSubData(from, GL_TEXTURE_2D, 0, 0, 0, 0, to, GL_TEXTURE_2D, 0, 0, 0, 0, screenWidth_, screenHeight_, 1);
}

bool SceneRenderer::Upscales() const { return renderScale_ < 1.0f && taaOn_ && postProcessEnabled_ && postProcessPipeline_ && Lit(); }

// How many pixels the scene is drawn with for a picture of this size.
glm::ivec2 SceneRenderer::DrawnSize(int width, int height) {
    // (SE_RENDER_SCALE=<0.5 to 1>: whatever the program asked for.)
    static const char* asked = std::getenv("SE_RENDER_SCALE");
    if (asked && asked[0]) SetRenderScale(static_cast<float>(std::atof(asked)));
    const bool smaller = Upscales() && width > 0 && height > 0;
    // The eight native TAA positions sample subpixel detail. A twofold footprint reduction leaves headroom for motion.
    const bool temporal = taaOn_ && postProcessEnabled_ && postProcessPipeline_ && Lit();
    vkgl::SetSurfaceLodBias(smaller ? std::log2(renderScale_) : temporal ? -1.0f : 0.0f);
    if (!smaller) return {width, height};
    return {std::max(1, static_cast<int>(std::lround(width * renderScale_))), std::max(1, static_cast<int>(std::lround(height * renderScale_)))};
}

glm::vec2 SceneRenderer::PictureJitter() {
    const uint32_t frame = taaFrame_++;
    if (Upscales()) return TemporalUpscale::Jitter(frame, renderScale_);
    const auto halton = [](int index, int base) {
        float f = 1.0f, r = 0.0f;
        for (int i = index; i > 0; i /= base) f /= static_cast<float>(base), r += f * static_cast<float>(i % base);
        return r;
    };
    const int   index = static_cast<int>(frame % 8u) + 1;
    const float u1 = halton(index, 2), u2 = halton(index, 3), sigma = 0.47f;
    const float inside = std::exp(-0.5f * (0.5f / sigma) * (0.5f / sigma));
    const float r      = sigma * std::sqrt(-2.0f * std::log((1.0f - u1) * inside + u1));
    return {r * std::cos(6.2831853f * u2), r * std::sin(6.2831853f * u2)};
}

bool SceneRenderer::UpscalePicture() {
    if (!upscale_) upscale_ = std::make_unique<TemporalUpscale>();
    TemporalUpscale::Frame in;
    in.Drawn  = {screenWidth_, screenHeight_}, in.Shown = {storedViewport_[2], storedViewport_[3]};
    in.Colour = hdrColorTexture_, in.Depth = gbuffer_->GetDepthTexture(), in.Moved = gbuffer_->GetMovedTexture();
    in.ViewProj = taaPlainProjection_ * sceneData_.ViewMatrix, in.Jitter = drawnJitter_, in.PreExposure = preExposure_;
    in.Levels = KeepsPicture() ? PictureHistory::kLevels : 1;
    if (!upscale_->Execute(in)) return false;
    picture_ = upscale_->GetTexture();
    return true;
}

// Temporal anti-aliasing: the jittered picture mixed with what it was (TemporalResolve.h), 4 % of
// the new one a frame (r.TemporalAACurrentFrameWeight).
void SceneRenderer::ResolvePicture() {
    static const bool lends = [] {
        const char* v = std::getenv("SE_LEND_PICTURE");
        return !v || v[0] != '0';
    }();
    picture_ = hdrColorTexture_;
    if (taaOn_ && gbuffer_ && gbufferDrawn_ && hdrColorTexture_ != 0 && Lit()) {
        SE_PROFILE_GPU_COLOR("TemporalAA", ProfilerColors::PeterRiver);
        if (!taaResolve_) taaResolve_ = std::make_unique<TemporalResolve>();
        taaResolve_->CurrentWeight() = 0.04f;
        taaResolve_->MovingWeight()  = 0.2f;
        taaResolve_->Levels()        = lends && KeepsPicture() ? PictureHistory::kLevels : 1;
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
        if (Upscales() && UpscalePicture()) return taaResolve_->Reset();
        if (upscale_) upscale_->Reset();
        // (Where each pixel was is worked out without the jitter: with the eye still the history is
        // read at the same pixel, not between pixels, and stays sharp as it gathers the 8 places.)
        if (taaResolve_->Execute(screenWidth_, screenHeight_, hdrColorTexture_, gbuffer_->GetDepthTexture(), gbuffer_->GetMovedTexture(), taaPlainProjection_ * sceneData_.ViewMatrix, preExposure_)) {
            if (lends) picture_ = taaResolve_->GetTexture();
            else CopyPicture(taaResolve_->GetTexture(), hdrColorTexture_);
        }
        glActiveTexture(GL_TEXTURE0);
    } else if (taaResolve_) {
        taaResolve_->Reset();
        if (upscale_) upscale_->Reset();
    }
}

bool SceneRenderer::KeepsPicture() const { return screenReflections_ || (ssgiPass_ && ssgiPass_->IsReady()) || screenProbeGi_; }

// The picture as it is now, before the lens, kept for the next frame's reflections of what is on the screen. The temporal
// pass's own is kept as it is, since that is not drawn over before the next frame has read it; the scene's target is, so: a copy.
void SceneRenderer::KeepPicture() {
    if (!KeepsPicture() || hdrColorTexture_ == 0) return history_.Reset();
    const PictureHistory::Seen seen{sceneData_.ProjectionMatrix * sceneData_.ViewMatrix, preExposure_};
    if (picture_ != hdrColorTexture_) history_.Lend(picture_, seen);
    else history_.Copy(picture_, hdrWidth_, hdrHeight_, kHdrFormat, seen);  // (its size as it was made: asked of the texture, the frame waited)
    if (!Lit()) history_.Reset();
}

// A debug view of the probes' light, over the finished picture and after that was kept for the
// next frame: the probes' rays read the kept one as light, and the surfaces are lit as always, so
// looking at the light does not change it. Steadied as the picture is.
void SceneRenderer::ShowProbeView() {
    if (screenProbeReady_ && screenProbes_ && screenProbes_->Config().DebugView > 0 && hdrColorTexture_ != 0) {
        ScreenProbeGather::Inputs in;
        in.Depth = gbuffer_->GetDepthTexture(), in.Normal = gbuffer_->GetNormalTexture(), in.Moved = gbuffer_->GetMovedTexture();
        in.View = sceneData_.ViewMatrix, in.Projection = sceneData_.ProjectionMatrix;
        if (uint32_t view = screenProbes_->DrawView(in, picture_, probeGiTexture_, temporalResolveOn_ && temporalResolve_ ? temporalResolve_->GetMemory() : 0, 0, voxelLighting_.get())) {
            const int kind = screenProbes_->Config().DebugView;
            if (taaOn_ && (kind == 1 || kind == 4 || kind == 5)) {
                if (!viewResolve_) viewResolve_ = std::make_unique<TemporalResolve>();
                viewResolve_->CurrentWeight() = 0.04f;
                viewResolve_->MovingWeight()  = 0.2f;
                if (viewResolve_->Execute(screenWidth_, screenHeight_, view, gbuffer_->GetDepthTexture(), gbuffer_->GetMovedTexture(), taaPlainProjection_ * sceneData_.ViewMatrix, preExposure_))
                    view = viewResolve_->GetTexture();
            }
            CopyPicture(view, hdrColorTexture_);
            picture_ = hdrColorTexture_;
        }
        glActiveTexture(GL_TEXTURE0);
    } else if (viewResolve_) {
        viewResolve_->Reset();
    }
}

// The end of a frame without light: what is seen through, the particles, and the picture shown as its
// colours are.
void SceneRenderer::FinishUnlitFrame() {
    afterSpan_.Begin(stats_.AfterGpuMs);
    RenderGlassPass();
    RenderParticlePass();
    if (postProcessEnabled_ && postProcessPipeline_ && postProcessPipeline_->IsInitialized() && hdrFBO_ != 0) {
        postProcessPipeline_->ExecutePlain(hdrColorTexture_, static_cast<GLuint>(originalFBO_), storedViewport_[2], storedViewport_[3]);
        UnbindFrameTextures();
    }
    afterSpan_.End();
}

void SceneRenderer::RunPost(uint32_t picture, int giView, uint32_t framebuffer, int width, int height) {
    // Temporarily disable Bloom when debug mode is active
    auto* bloomPass       = postProcessPipeline_->GetPass<BloomPass>();
    bool  bloomWasEnabled = bloomPass ? bloomPass->IsEnabled() : false;
    // (The probes' views that are colours, not light: the same from frame to frame, whatever the
    // exposure does.)
    const bool colours = giView > 0 && !ScreenProbeGather::ViewIsLight(giView);
    if (auto* tone = postProcessPipeline_->GetPass<TonemappingPass>()) tone->SetFixedExposure(colours ? 1.0f : 0.0f);
    if (bloomPass && (debugMode_ > 0 || colours)) bloomPass->SetEnabled(false);
    postProcessPipeline_->Marks = &giMarks_;
    if (LensFlare::Wanted() && gbuffer_) {
        const DirectionalLightData& sun = sceneData_.directional_light;
        const Vector3 light = sun.Active ? sun.Color * sun.Intensity : Vector3(0.0f);
        postProcessPipeline_->SetFlareSun(LensFlare::Sun::Of(-glm::normalize(sun.Direction), light, sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, gbuffer_->GetDepthTexture()));
    }
    postProcessPipeline_->Execute(picture, 0, framebuffer, width, height);
    if (bloomPass) bloomPass->SetEnabled(bloomWasEnabled);
}

bool SceneRenderer::DrawProbeViews(const std::vector<int>& views, const std::function<void(int view, std::vector<uint8_t> pixels, int w, int h)>& shown) {
    if (!screenProbeReady_ || !screenProbes_ || !postProcessPipeline_ || !postProcessEnabled_ || hdrColorTexture_ == 0 || !gbuffer_) return false;
    GLint viewport[4], framebuffer = 0, format = 0, pack = 4;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    const int w = storedViewport_[2], h = storedViewport_[3];
    // The frame's own light put aside, and a target the size of the window.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hdrColorTexture_);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    GLuint made[2] = {0, 0}, target = 0;
    glGenTextures(2, made);
    glBindTexture(GL_TEXTURE_2D, made[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, static_cast<GLenum>(format), screenWidth_, screenHeight_);
    glBindTexture(GL_TEXTURE_2D, made[1]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, made[1], 0);
    CopyPicture(picture_, made[0]);

    ScreenProbeGather::Inputs in;
    in.Depth = gbuffer_->GetDepthTexture(), in.Normal = gbuffer_->GetNormalTexture(), in.Moved = gbuffer_->GetMovedTexture();
    in.View = sceneData_.ViewMatrix, in.Projection = sceneData_.ProjectionMatrix;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int view : views) {
        const uint32_t drawn = screenProbes_->DrawView(in, made[0], probeGiTexture_, temporalResolveOn_ && temporalResolve_ ? temporalResolve_->GetMemory() : 0, view, voxelLighting_.get());
        if (!drawn) continue;
        if (StageDump::Active()) {
            StageDump::Write(("view_" + std::string(view < 10 ? "0" : "") + std::to_string(view)).c_str(), drawn, GL_TEXTURE_2D, 0, 3);
            if (view == 16) StageDump::Write("spread", drawn, GL_TEXTURE_2D, 3, 1);
        }
        CopyPicture(drawn, hdrColorTexture_);
        RunPost(hdrColorTexture_, view, target, w, h);
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 3);
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
        shown(view, std::move(pixels), w, h);
    }
    CopyPicture(made[0], hdrColorTexture_);

    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glDeleteFramebuffers(1, &target);
    glDeleteTextures(2, made);
    for (int i = 0; i < 16; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    return true;
}

}  // namespace se
