#include "engine/renderer/SSGIPass.h"

#include <glad/glad.h>

#include <algorithm>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

// The rays, at the work size. Each point sends RayCount rays over its half-sphere, turned by a
// per-pixel angle so that neighbours look in other directions (the blur then mixes them). Along
// a ray the depth buffer is tested at points that grow apart with the distance. A point that has
// gone behind what the screen shows, by less than that surface could be thick, has met it; one
// further behind is passing behind something nearer the eye and goes on. What it met, if its own
// bounce is not baked and it faces the ray, gives back the light it had in the last frame.
//
// SH: uniform over the half-sphere, each ray weighs 2 pi / N; c_lm = sum L Y_lm(d) 2 pi / N.
static const char* kTraceSource = R"(
#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;

layout(rgba16f, binding = 0) uniform writeonly image2D uSH0;
layout(rgba16f, binding = 1) uniform writeonly image2D uSH1;
layout(rgba16f, binding = 2) uniform writeonly image2D uSH2;
layout(rgba16f, binding = 3) uniform writeonly image2D uSH3;

uniform sampler2D uDepth;    // this frame's depth
uniform sampler2D uNormal;   // its normals (world), w 2 on mirrors
uniform sampler2D uAlbedo;   // a: 1 where the surface's own bounce is not baked
uniform sampler2D uHistory;  // the last frame's picture, before the lens

uniform mat4  uViewProj, uInvViewProj, uPrevViewProj;
uniform vec2  uProj;        // the projection's [2][2] and [3][2]
uniform vec2  uResolution;  // the work size
uniform int   uRays, uSteps;
uniform float uReach, uIntensity;
uniform float uSkipGround;  // 1: what faces up is left out (the ground's bounce is given whole)

const float kPi = 3.14159265;

float ahead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }
vec4  basis(vec3 d) { return vec4(0.282095, 0.488603 * d.y, 0.488603 * d.z, 0.488603 * d.x); }

void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= int(uResolution.x) || px.y >= int(uResolution.y)) return;
    vec2  uv    = (vec2(px) + 0.5) / uResolution;
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    vec3  c0 = vec3(0.0), c1 = vec3(0.0), c2 = vec3(0.0), c3 = vec3(0.0);
    if (depth < 0.99999 && dot(n, n) > 1e-4 && !any(isnan(n))) {
        n          = normalize(n);
        vec4 wp    = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
        vec3 p     = wp.xyz / wp.w;
        float here = (uViewProj * vec4(p, 1.0)).w;
        vec3 t     = normalize(abs(n.y) < 0.95 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
        vec3 b     = cross(n, t);
        float grain = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))));
        vec3 from  = p + n * (0.012 + 0.004 * here);
        for (int k = 0; k < uRays; ++k) {
            float cosT = 1.0 - (float(k) + 0.5) / float(uRays);
            float sinT = sqrt(max(0.0, 1.0 - cosT * cosT));
            float phi  = 2.0 * kPi * (float(k) * 0.618034 + grain);
            vec3  d    = t * (sinT * cos(phi)) + b * (sinT * sin(phi)) + n * cosT;
            vec3  light = vec3(0.0);
            for (int i = 0; i < uSteps; ++i) {
                float f    = (float(i) + 0.5 + 0.5 * grain) / float(uSteps);
                vec3  q    = from + d * (uReach * f * f);
                vec4  clip = uViewProj * vec4(q, 1.0);
                if (clip.w <= 0.05) break;
                vec2 at = clip.xy / clip.w * 0.5 + 0.5;
                if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, vec2(1.0)))) break;
                float behind = clip.w - ahead(at);
                if (behind < 0.01 + 0.004 * here) continue;
                if (behind > 0.30 + 0.02 * clip.w) continue;
                vec4 nm  = textureLod(uNormal, at, 0.0);
                vec3 met = normalize(nm.xyz);
                if (textureLod(uAlbedo, at, 0.0).a > 0.5 && nm.w < 1.5 && dot(met, d) < 0.15 && (uSkipGround < 0.5 || met.y < 0.85)) {
                    vec4 was = uPrevViewProj * vec4(q, 1.0);
                    vec2 old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
                    if (was.w > 0.05 && all(greaterThan(old, vec2(0.0))) && all(lessThan(old, vec2(1.0)))) {
                        vec3 l = textureLod(uHistory, old, 0.0).rgb;
                        if (!any(isnan(l)) && !any(isinf(l))) light = min(l, vec3(6.0));
                    }
                }
                break;
            }
            vec4 y = basis(d);
            c0 += light * y.x;
            c1 += light * y.y;
            c2 += light * y.z;
            c3 += light * y.w;
        }
        float w = 2.0 * kPi / float(uRays) * uIntensity;
        c0 *= w, c1 *= w, c2 *= w, c3 *= w;
    }
    imageStore(uSH0, px, vec4(c0, 1.0));
    imageStore(uSH1, px, vec4(c1, 0.0));
    imageStore(uSH2, px, vec4(c2, 0.0));
    imageStore(uSH3, px, vec4(c3, 0.0));
}
)";

// To the screen size: each pixel mixes the traced points around it that lie on its own surface
// (near in depth, facing the same way) and reads the light with its own normal. Irradiance from
// L1 SH: E(n) = pi c0 Y0 + 2 pi / 3 sum c1m Y1m(n); written as E / pi.
static const char* kResolveSource = R"(
#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;

layout(rgba16f, binding = 0) uniform writeonly image2D uOut;

uniform sampler2D uSH0, uSH1, uSH2, uSH3;  // at the work size
uniform sampler2D uNormal, uDepth;         // at the screen size

uniform vec2 uOutputResolution, uWorkResolution;
uniform vec2 uProj;
uniform int  uRadius, uDebugMode;

float ahead(float d) { return uProj.y / (d * 2.0 - 1.0 + uProj.x); }

void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= int(uOutputResolution.x) || px.y >= int(uOutputResolution.y)) return;
    vec2  uv    = (vec2(px) + 0.5) / uOutputResolution;
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) {
        imageStore(uOut, px, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }
    n       = normalize(n);
    float z = ahead(depth);
    ivec2 work = ivec2(uWorkResolution);
    ivec2 base = ivec2(floor(uv * uWorkResolution - 0.5));
    vec3  s0 = vec3(0.0), s1 = vec3(0.0), s2 = vec3(0.0), s3 = vec3(0.0);
    float total = 0.0;
    for (int dy = -uRadius; dy <= uRadius + 1; ++dy) {
        for (int dx = -uRadius; dx <= uRadius + 1; ++dx) {
            ivec2 q = clamp(base + ivec2(dx, dy), ivec2(0), work - 1);
            vec2  at = (vec2(q) + 0.5) / uWorkResolution;
            float dq = textureLod(uDepth, at, 0.0).r;
            vec3  nq = textureLod(uNormal, at, 0.0).xyz;
            if (dq >= 0.99999 || dot(nq, nq) < 1e-4) continue;
            float r2 = float(dx * dx + dy * dy);
            float w  = exp(-r2 / float(uRadius * uRadius + 1)) * pow(max(dot(n, normalize(nq)), 0.0), 16.0) *
                      exp(-abs(ahead(dq) - z) / (0.02 + 0.03 * z));
            if (w < 1e-4) continue;
            s0 += texelFetch(uSH0, q, 0).rgb * w;
            s1 += texelFetch(uSH1, q, 0).rgb * w;
            s2 += texelFetch(uSH2, q, 0).rgb * w;
            s3 += texelFetch(uSH3, q, 0).rgb * w;
            total += w;
        }
    }
    if (total > 0.0) s0 /= total, s1 /= total, s2 /= total, s3 /= total;
    if (uDebugMode == 1) {
        imageStore(uOut, px, vec4(abs(s0) + abs(s1) + abs(s2) + abs(s3), 1.0));
        return;
    }
    vec3 e = max(vec3(0.0), s0 * 0.282095 + (2.0 / 3.0) * 0.488603 * (s1 * n.y + s2 * n.z + s3 * n.x));
    imageStore(uOut, px, vec4(uDebugMode == 2 ? e * 2.0 : e, 1.0));
}
)";

SSGIPass::SSGIPass() = default;

SSGIPass::~SSGIPass() { Shutdown(); }

bool SSGIPass::Init(int width, int height) {
    if (initialized_) return true;
    traceShader_ = std::make_shared<ComputeShader>();
    if (!traceShader_->LoadFromSource(kTraceSource)) {
        SE_LOG_ERROR("[SSGI] The trace shader did not compile: no screen-space bounce");
        traceShader_.reset();
        return false;
    }
    resolveShader_ = std::make_shared<ComputeShader>();
    if (!resolveShader_->LoadFromSource(kResolveSource)) {
        SE_LOG_ERROR("[SSGI] The resolve shader did not compile: no screen-space bounce");
        traceShader_.reset();
        resolveShader_.reset();
        return false;
    }
    screenWidth_  = width;
    screenHeight_ = height;
    workWidth_    = std::max(1, static_cast<int>(static_cast<float>(width) * config_.ResolutionScale));
    workHeight_   = std::max(1, static_cast<int>(static_cast<float>(height) * config_.ResolutionScale));
    CreateTextures();
    initialized_ = true;
    return true;
}

void SSGIPass::Shutdown() {
    if (!initialized_) return;
    DestroyTextures();
    traceShader_.reset();
    resolveShader_.reset();
    initialized_ = false;
}

void SSGIPass::Resize(int width, int height) {
    const int w = std::max(1, static_cast<int>(static_cast<float>(width) * config_.ResolutionScale));
    const int h = std::max(1, static_cast<int>(static_cast<float>(height) * config_.ResolutionScale));
    if (screenWidth_ == width && screenHeight_ == height && workWidth_ == w && workHeight_ == h && finalRadianceTex_ != 0) return;
    screenWidth_  = width;
    screenHeight_ = height;
    workWidth_    = w;
    workHeight_   = h;
    DestroyTextures();
    CreateTextures();
}

void SSGIPass::CreateTextures() {
    auto make = [](uint32_t& tex, int w, int h) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    for (uint32_t& tex : shCoeffTex_) make(tex, workWidth_, workHeight_);
    make(finalRadianceTex_, screenWidth_, screenHeight_);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void SSGIPass::DestroyTextures() {
    for (uint32_t& tex : shCoeffTex_) {
        if (tex) glDeleteTextures(1, &tex);
        tex = 0;
    }
    if (finalRadianceTex_) glDeleteTextures(1, &finalRadianceTex_);
    finalRadianceTex_ = 0;
}

bool SSGIPass::Execute(uint32_t depthTex, uint32_t normalTex, uint32_t albedoTex, uint32_t historyTex, const glm::mat4& projection, const glm::mat4& view,
                       const glm::mat4& prevViewProj, bool skipGround) {
    if (!initialized_ || !config_.Enabled || historyTex == 0 || !traceShader_ || !resolveShader_) return false;
    const glm::mat4 viewProj = projection * view;
    const glm::vec2 proj(projection[2][2], projection[3][2]);
    auto bind = [](int unit, uint32_t tex) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, tex);
    };

    traceShader_->Bind();
    for (int i = 0; i < 4; ++i) glBindImageTexture(i, shCoeffTex_[i], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    bind(0, depthTex);
    bind(1, normalTex);
    bind(2, albedoTex);
    bind(3, historyTex);
    traceShader_->SetInt("uDepth", 0);
    traceShader_->SetInt("uNormal", 1);
    traceShader_->SetInt("uAlbedo", 2);
    traceShader_->SetInt("uHistory", 3);
    traceShader_->SetMat4("uViewProj", viewProj);
    traceShader_->SetMat4("uInvViewProj", glm::inverse(viewProj));
    traceShader_->SetMat4("uPrevViewProj", prevViewProj);
    traceShader_->SetVec2("uProj", proj);
    traceShader_->SetVec2("uResolution", glm::vec2(workWidth_, workHeight_));
    traceShader_->SetInt("uRays", std::max(1, config_.RayCount));
    traceShader_->SetInt("uSteps", std::max(1, config_.StepsPerRay));
    traceShader_->SetFloat("uReach", config_.MaxDistance);
    traceShader_->SetFloat("uIntensity", config_.Intensity);
    traceShader_->SetFloat("uSkipGround", skipGround ? 1.0f : 0.0f);
    traceShader_->DispatchAndWait((workWidth_ + 7) / 8, (workHeight_ + 7) / 8, 1);

    resolveShader_->Bind();
    glBindImageTexture(0, finalRadianceTex_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    for (int i = 0; i < 4; ++i) bind(i, shCoeffTex_[i]);
    bind(4, normalTex);
    bind(5, depthTex);
    resolveShader_->SetInt("uSH0", 0);
    resolveShader_->SetInt("uSH1", 1);
    resolveShader_->SetInt("uSH2", 2);
    resolveShader_->SetInt("uSH3", 3);
    resolveShader_->SetInt("uNormal", 4);
    resolveShader_->SetInt("uDepth", 5);
    resolveShader_->SetVec2("uOutputResolution", glm::vec2(screenWidth_, screenHeight_));
    resolveShader_->SetVec2("uWorkResolution", glm::vec2(workWidth_, workHeight_));
    resolveShader_->SetVec2("uProj", proj);
    resolveShader_->SetInt("uRadius", std::max(0, config_.BlurRadius));
    resolveShader_->SetInt("uDebugMode", config_.DebugMode);
    resolveShader_->DispatchAndWait((screenWidth_ + 7) / 8, (screenHeight_ + 7) / 8, 1);
    glActiveTexture(GL_TEXTURE0);
    return true;
}

}  // namespace se
