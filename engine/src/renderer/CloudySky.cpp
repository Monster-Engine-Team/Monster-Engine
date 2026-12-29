#include "engine/renderer/CloudySky.h"

#include <algorithm>
#include <cstdlib>

#include <gtc/matrix_transform.hpp>

#include "engine/renderer/CloudPass.h"
#include "engine/renderer/PBRMaterial.h"

namespace se {

bool CloudySky::Wanted() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLOUD_SKY");
        return !(v && v[0] == '0');
    }();
    return on;
}

void CloudySky::SetClear(const IBLData& given, float preExposure) {
    clearPreExposed_ = given.PreExposed > 0.0f ? given.PreExposed : 1.0f;
    clearUnit_       = std::max(preExposure / clearPreExposed_ * given.SkyIntensity, 1e-6f);
}

void CloudySky::DrawFace(CloudPass& clouds) {
    if (!fbo_) glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face_, cube_, 0);
    glViewport(0, 0, kSize, kSize);
    const glm::mat4 view = IBLRefresher::FaceView(face_) * glm::translate(glm::mat4(1.0f), -clouds.FrameData().CameraPos);
    clouds.DrawSky(glm::inverse(glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f) * view), makingUnit_);
    ++face_;
}

void CloudySky::Advance(CloudPass& clouds) {
    if (clouds.FrameData().SkyCubemap == 0) return;
    const bool atOnce = !maps_.Current().Valid;
    do {
        if (!maps_.Busy()) {
            cube_ = maps_.BeginCube(kSize), face_ = 0;
            makingUnit_ = clearUnit_, makingPreExposed_ = clearPreExposed_;
        }
        if (face_ < kFaces) {
            DrawFace(clouds);
            if (face_ == kFaces) maps_.CubeDrawn();
        } else if (maps_.Step()) {
            madePreExposed_ = makingPreExposed_;
        }
    } while (atOnce && !maps_.Current().Valid);
}

void CloudySky::Give(IBLData& sky) const {
    const IBLResult& made = maps_.Current();
    if (!made.Valid || !sky.HasCubemaps()) return;
    sky.IrradianceCubemap    = made.IrradianceCubemap;
    sky.PrefilteredCubemap   = made.PrefilteredCubemap;
    sky.PrefilteredMipLevels = made.PrefilteredMipLevels;
    // (The maps may be of the sky before this one, made at another pre-exposure.)
    sky.Intensity *= clearPreExposed_ / madePreExposed_;
}

void CloudySky::Release() {
    maps_.Release();
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    fbo_ = cube_ = 0, face_ = 0;
}

}  // namespace se
