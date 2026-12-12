#include "engine/renderer/TemporalResolve.h"

#include <glad/glad.h>

#include <algorithm>
#include <string>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

namespace {

const char* kResolve = R"(#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uNow, uHistory, uDepth;
uniform mat4  uInvViewProj, uPrevViewProj;
uniform ivec2 uScreen;
uniform float uHistoryScale, uWeight, uMovingWeight;
uniform int   uHasHistory;
vec3 toYCoCg(vec3 c) { return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }
vec3 fromYCoCg(vec3 y) { return vec3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z); }
// The history between its pixels by a Catmull-Rom curve, in five bilinear reads (the corners left
// out): read plainly, between two pixels, it lost a little sharpness every frame the eye moved.
vec3 historyAt(vec2 uv) {
    vec2 size = vec2(uScreen), at = uv * size, c = floor(at - 0.5) + 0.5, f = at - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2, t0 = (c - 1.0) / size, t3 = (c + 2.0) / size, t12 = (c + w2 / w12) / size;
    vec4 sum = vec4(textureLod(uHistory, vec2(t12.x, t0.y), 0.0).rgb, 1.0) * (w12.x * w0.y)
             + vec4(textureLod(uHistory, vec2(t0.x, t12.y), 0.0).rgb, 1.0) * (w0.x * w12.y)
             + vec4(textureLod(uHistory, vec2(t12.x, t12.y), 0.0).rgb, 1.0) * (w12.x * w12.y)
             + vec4(textureLod(uHistory, vec2(t3.x, t12.y), 0.0).rgb, 1.0) * (w3.x * w12.y)
             + vec4(textureLod(uHistory, vec2(t12.x, t3.y), 0.0).rgb, 1.0) * (w12.x * w3.y);
    return max(sum.rgb / sum.a, vec3(0.0));
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec4 now = texelFetch(uNow, px, 0);
    if (uHasHistory == 0 || any(isnan(now.rgb)) || any(isinf(now.rgb))) { imageStore(uOut, px, vec4(max(now.rgb, vec3(0.0)), now.a)); return; }
    // The nine pixels round it: their mean and spread, and the nearest surface among them (an edge
    // goes with what is in front of it).
    vec3  m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(1e30), hi = vec3(-1e30);
    float depth = 1.0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            ivec2 q = clamp(px + ivec2(i, j), ivec2(0), uScreen - 1);
            vec3  c = toYCoCg(max(texelFetch(uNow, q, 0).rgb, vec3(0.0)));
            m1 += c, m2 += c * c, lo = min(lo, c), hi = max(hi, c);
            depth = min(depth, texelFetch(uDepth, q, 0).r);
        }
    m1 /= 9.0, m2 /= 9.0;
    vec3 dev = sqrt(max(m2 - m1 * m1, vec3(0.0)));
    lo = max(lo, m1 - 1.25 * dev), hi = min(hi, m1 + 1.25 * dev);
    vec2 uv  = (vec2(px) + 0.5) / vec2(uScreen);
    vec4 w   = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 was = uPrevViewProj * vec4(w.xyz / w.w, 1.0);
    vec2 old = was.xy / max(was.w, 1e-6) * 0.5 + 0.5;
    if (was.w <= 0.0 || any(lessThan(old, vec2(0.0))) || any(greaterThan(old, vec2(1.0)))) { imageStore(uOut, px, now); return; }
    vec3 had = historyAt(old) * uHistoryScale;
    if (any(isnan(had)) || any(isinf(had))) { imageStore(uOut, px, now); return; }
    vec3  h  = clamp(toYCoCg(max(had, vec3(0.0))), lo, hi), n = toYCoCg(max(now.rgb, vec3(0.0)));
    // (more of the new picture where the pixel moved on the screen: Unreal's TAA goes to 0.2 at 40 px a frame)
    float take = mix(uWeight, max(uWeight, uMovingWeight), clamp(length((old - uv) * vec2(uScreen)) / 40.0, 0.0, 1.0));
    float wn = take / (1.0 + n.x), wh = (1.0 - take) / (1.0 + h.x);
    imageStore(uOut, px, vec4(max(fromYCoCg((n * wn + h * wh) / (wn + wh)), vec3(0.0)), now.a));
}
)";

}  // namespace

TemporalResolve::TemporalResolve() = default;
TemporalResolve::~TemporalResolve() { Shutdown(); }

void TemporalResolve::Shutdown() {
    for (uint32_t& t : texture_)
        if (t) glDeleteTextures(1, &t), t = 0;
    shader_.reset();
    width_ = height_ = 0;
    valid_ = false;
}

bool TemporalResolve::Execute(int width, int height, uint32_t color, uint32_t depth, const glm::mat4& viewProj, float preExposure) {
    if (failed_ || width <= 0 || height <= 0 || !color || !depth) return false;
    if (!shader_) {
        shader_ = std::make_shared<ComputeShader>();
        if (!shader_->LoadFromSource(kResolve)) {
            SE_LOG_ERROR("[temporal resolve] the shader did not build");
            shader_.reset();
            failed_ = true;
            return false;
        }
    }
    if (width != width_ || height != height_) {
        for (uint32_t& t : texture_) {
            if (t) glDeleteTextures(1, &t);
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        width_ = width, height_ = height, valid_ = false;
    }
    const int prev = cur_;
    cur_           = 1 - cur_;
    shader_->Bind();
    glBindImageTexture(0, texture_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, color);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texture_[prev]);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, depth);
    glActiveTexture(GL_TEXTURE0);
    shader_->SetInt("uNow", 0), shader_->SetInt("uHistory", 1), shader_->SetInt("uDepth", 2);
    shader_->SetMat4("uInvViewProj", glm::inverse(viewProj));
    shader_->SetMat4("uPrevViewProj", wasViewProj_);
    shader_->SetFloat("uHistoryScale", preExposure / std::max(wasPreExposure_, 1e-12f));
    shader_->SetFloat("uWeight", std::clamp(currentWeight_, 0.01f, 1.0f));
    shader_->SetFloat("uMovingWeight", std::clamp(movingWeight_, 0.0f, 1.0f));
    shader_->SetInt("uHasHistory", valid_ ? 1 : 0);
    glUniform2i(glGetUniformLocation(shader_->GetID(), "uScreen"), width, height);
    shader_->Dispatch(static_cast<uint32_t>((width + 7) / 8), static_cast<uint32_t>((height + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    wasViewProj_    = viewProj;
    wasPreExposure_ = preExposure;
    valid_          = true;
    return true;
}

}  // namespace se
