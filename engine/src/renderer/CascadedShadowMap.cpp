#include "engine/renderer/CascadedShadowMap.h"

#include <glad/glad.h>
#include <gtc/matrix_transform.hpp>

#include "engine/Camera.h"
#include "engine/Log.h"

#include <cmath>
#include <cstdlib>

namespace se {

CascadedShadowMap::~CascadedShadowMap() {
    Shutdown();
}

void CascadedShadowMap::Init(int resolution) {
    if (initialized_) return;
    
    resolution_ = resolution;
    
    // Create FBO
    glGenFramebuffers(1, &shadowFBO_);
    
    // Create texture array for cascades
    glGenTextures(1, &shadowTextureArray_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, shadowTextureArray_);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, 
                 resolution_, resolution_, CASCADE_COUNT, 
                 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    float borderColor[] = {1.0f, 1.0f, 1.0f, 1.0f};
    glTexParameterfv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BORDER_COLOR, borderColor);
    
    // Attach to FBO
    glBindFramebuffer(GL_FRAMEBUFFER, shadowFBO_);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, shadowTextureArray_, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        SE_LOG_ERROR("[CSM] Framebuffer incomplete");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    
    initialized_ = true;
    SE_LOG_INFO("[CSM] Initialized: {} cascades at {}x{}", CASCADE_COUNT, resolution_, resolution_);
}

void CascadedShadowMap::Shutdown() {
    if (shadowFBO_) {
        glDeleteFramebuffers(1, &shadowFBO_);
        shadowFBO_ = 0;
    }
    if (shadowTextureArray_) {
        glDeleteTextures(1, &shadowTextureArray_);
        shadowTextureArray_ = 0;
    }
    if (cacheArray_) {
        glDeleteTextures(1, &cacheArray_);
        cacheArray_ = 0;
    }
    initialized_ = false;
}

void CascadedShadowMap::BeginShadowPass() {
    if (!initialized_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, shadowFBO_);
    glViewport(0, 0, resolution_, resolution_);
}

void CascadedShadowMap::BeginCascade(int cascadeIndex, bool clear) {
    if (!initialized_ || cascadeIndex < 0 || cascadeIndex >= CASCADE_COUNT) return;
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, shadowTextureArray_, 0, cascadeIndex);
    if (clear) glClear(GL_DEPTH_BUFFER_BIT);
}

uint32_t CascadedShadowMap::GetCacheArray() {
    if (!initialized_ || cacheArray_) return cacheArray_;
    glGenTextures(1, &cacheArray_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, cacheArray_);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, resolution_, resolution_, CASCADE_COUNT, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    return cacheArray_;
}

void CascadedShadowMap::EndShadowPass() {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void CascadedShadowMap::CalculateSplitDepths(float nearPlane, float farPlane) {
    // Practical split scheme (mix of uniform and logarithmic)
    for (int i = 0; i < NEAR_CASCADES; i++) {
        float p = static_cast<float>(i + 1) / static_cast<float>(NEAR_CASCADES);
        float logSplit = nearPlane * std::pow(farPlane / nearPlane, p);
        float uniformSplit = nearPlane + (farPlane - nearPlane) * p;
        cascadeData_[i].SplitDepth = splitLambda_ * logSplit + (1.0f - splitLambda_) * uniformSplit;
    }
}

glm::mat4 CascadedShadowMap::CalculateLightSpaceMatrix(const Camera& camera, const glm::vec3& lightDir, float aspectRatio, float nearSplit, float farSplit, CascadeData& out) {
    float fov = glm::radians(camera.GetZoom());
    
    // Calculate frustum corners in world space
    glm::mat4 proj = glm::perspective(fov, aspectRatio, nearSplit, farSplit);
    glm::mat4 view = camera.getViewMatrix();
    glm::mat4 invVP = glm::inverse(proj * view);
    
    glm::vec3 frustumCorners[8] = {
        glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec3( 1.0f, -1.0f, -1.0f),
        glm::vec3(-1.0f,  1.0f, -1.0f), glm::vec3( 1.0f,  1.0f, -1.0f),
        glm::vec3(-1.0f, -1.0f,  1.0f), glm::vec3( 1.0f, -1.0f,  1.0f),
        glm::vec3(-1.0f,  1.0f,  1.0f), glm::vec3( 1.0f,  1.0f,  1.0f)
    };
    
    glm::vec3 center(0.0f);
    for (int i = 0; i < 8; i++) {
        glm::vec4 corner = invVP * glm::vec4(frustumCorners[i], 1.0f);
        frustumCorners[i] = glm::vec3(corner) / corner.w;
        center += frustumCorners[i];
    }
    center /= 8.0f;
    
    // Calculate max radius to make the shadow map stable under rotation
    float radius = 0.0f;
    for (int i = 0; i < 8; i++) {
        float dist = glm::length(frustumCorners[i] - center);
        radius = glm::max(radius, dist);
    }
    radius = std::ceil(radius * 16.0f) / 16.0f; // Round up for stability
    out.Center = center;
    out.Radius = radius;
    
    // Create light view matrix
    glm::vec3 up = glm::abs(lightDir.y) < 0.999f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
    // Position light far away to catch tall casters. Placed along the sun at whole steps of 32 m
    // (its depth range, 800 m, holds that): a cascade that moves only across the sun keeps its
    // depths, and the sun cache's map is copied as it is (SceneRenderer::SunCacheSlot).
    // SE_SUN_STEP=0: where the slice's middle is, as before.
    static const bool stepped = [] {
        const char* v = std::getenv("SE_SUN_STEP");
        return !(v && v[0] == '0');
    }();
    // (The box ends 200 m past the anchor, which is up to half a step off the middle: a wider slice has it as many times as deep.)
    const float     deep     = std::max(radius / 184.0f, 1.0f), step = 32.0f * deep;
    const float     along    = glm::dot(center, lightDir);
    const glm::vec3 anchor   = stepped ? center + lightDir * (std::round(along / step) * step - along) : center;
    glm::vec3       lightPos = anchor - lightDir * (200.0f * deep);
    glm::mat4 lightView = glm::lookAt(lightPos, anchor, up);
    
    // Create orthographic projection based on sphere radius
    // This makes the projection invariant to camera rotation
    glm::vec3 minBounds = glm::vec3(-radius, -radius, -400.0f * deep);
    glm::vec3 maxBounds = glm::vec3(radius, radius, 400.0f * deep);
    
    // Stabilization: Snap center to texel grid
    glm::mat4 lightProj = glm::ortho(minBounds.x, maxBounds.x, minBounds.y, maxBounds.y, minBounds.z, maxBounds.z);
    glm::mat4 shadowMatrix = lightProj * lightView;
    
    glm::vec4 shadowOrigin = shadowMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    shadowOrigin *= (float)resolution_ / 2.0f;
    
    glm::vec4 roundedOrigin = glm::round(shadowOrigin);
    glm::vec4 roundOffset = roundedOrigin - shadowOrigin;
    roundOffset *= 2.0f / (float)resolution_;
    roundOffset.z = 0.0f;
    roundOffset.w = 0.0f;
    
    lightProj[3] += roundOffset;
    
    return lightProj * lightView;
}

void CascadedShadowMap::CalculateCascades(const Camera& camera, const glm::vec3& lightDir, float aspectRatio, float maxDistance, float farDistance) {
    float nearPlane = 0.1f;
    float farPlane = glm::min(maxDistance, 300.0f); // Increase max distance
    
    CalculateSplitDepths(nearPlane, farPlane);
    count_ = farDistance > farPlane * 1.01f ? CASCADE_COUNT : NEAR_CASCADES;
    for (int i = NEAR_CASCADES; i < count_; ++i)
        cascadeData_[i].SplitDepth = farPlane * std::pow(farDistance / farPlane, static_cast<float>(i + 1 - NEAR_CASCADES) / static_cast<float>(CASCADE_COUNT - NEAR_CASCADES));

    float prevSplit = nearPlane;
    for (int i = 0; i < count_; i++) {
        cascadeData_[i].ViewProjection = CalculateLightSpaceMatrix(camera, lightDir, aspectRatio, prevSplit, cascadeData_[i].SplitDepth, cascadeData_[i]);
        prevSplit = cascadeData_[i].SplitDepth;
    }
}

}  // namespace se
