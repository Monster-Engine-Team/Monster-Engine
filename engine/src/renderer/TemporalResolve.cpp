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
// What the next frame must know of this one's surfaces: how far ahead each is (m; was it the same
// one?) and how many frames its picture has gathered since its history was lost.
layout(rg16f, binding = 1) uniform writeonly image2D uOutMemory;
uniform sampler2D uNow, uHistory, uDepth, uMoved, uMemory;
uniform mat4  uInvViewProj, uViewProj, uPrevViewProj;
// 1: the picture is light: only the history's pixels of the same surface are read. 0: a finished
// picture, whose history is held within the pixels round it alone, as Unreal's TemporalAA does: with
// the history of every pixel just uncovered thrown away, the edges behind what moves had steps.
uniform int   uSurfaces;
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
const float kMostFrames = 64.0;
vec3  worldAt(vec2 uv, float depth) { vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0); return w.xyz / w.w; }
float aheadOf(mat4 m, vec3 p) { return min(dot(vec4(m[0].w, m[1].w, m[2].w, m[3].w), vec4(p, 1.0)), 60000.0); }
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec4  now = texelFetch(uNow, px, 0);
    vec2  uv  = (vec2(px) + 0.5) / vec2(uScreen);
    vec3  own = worldAt(uv, texelFetch(uDepth, px, 0).r);
    float ahead = aheadOf(uViewProj, own);
    if (uHasHistory == 0 || any(isnan(now.rgb)) || any(isinf(now.rgb))) {
        imageStore(uOut, px, vec4(max(now.rgb, vec3(0.0)), now.a));
        imageStore(uOutMemory, px, vec4(ahead, 1.0, 0.0, 0.0));
        return;
    }
    // The nine pixels round it: their mean and spread.
    vec3  m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(1e30), hi = vec3(-1e30);
    float mid = texelFetch(uDepth, px, 0).r;
    vec4  alike = vec4(0.0);  // the mean of those of the pixel's own surface
    float side[4] = float[4](mid, mid, mid, mid);
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            ivec2 q = clamp(px + ivec2(i, j), ivec2(0), uScreen - 1);
            vec3  c = toYCoCg(max(texelFetch(uNow, q, 0).rgb, vec3(0.0)));
            m1 += c, m2 += c * c, lo = min(lo, c), hi = max(hi, c);
            float d = texelFetch(uDepth, q, 0).r;
            if (abs((1.0 - d) - (1.0 - mid)) <= 0.02 * max(1.0 - mid, 1e-7)) alike += vec4(c, 1.0);
            if (i == 0 && j != 0) side[j < 0 ? 0 : 1] = d;
            if (j == 0 && i != 0) side[i < 0 ? 2 : 3] = d;
        }
    m1 /= 9.0, m2 /= 9.0;
    vec3 dev = sqrt(max(m2 - m1 * m1, vec3(0.0)));
    lo = max(lo, m1 - 1.25 * dev), hi = min(hi, m1 + 1.25 * dev);
    // (As this pixel's own surface moved. Taken from the nearest surface of the nine, as Unreal does, the
    // pixels beside a moving body went with it and carried a ring of dots round its outline.)
    vec4 was    = uPrevViewProj * vec4(own - texelFetch(uMoved, px, 0).xyz, 1.0);
    vec2 old    = was.xy / max(was.w, 1e-6) * 0.5 + 0.5;
    bool lost   = was.w <= 0.0 || any(lessThan(old, vec2(0.0))) || any(greaterThan(old, vec2(1.0)));
    vec3  had    = vec3(0.0);
    float frames = 0.0;
    if (!lost) {
        // Was it the same surface there? As far ahead then as this pixel's would have been, give or take
        // a hundredth and what one pixel of slope is worth. Where it was not, something stood in front
        // that has gone: its picture is not this surface's past.
        float slope = min(abs(side[0] - mid), abs(side[1] - mid)) + min(abs(side[2] - mid), abs(side[3] - mid));
        float give  = 0.01 + 2.0 * slope / max(1.0 - mid, 1e-7);
        float then  = min(was.w, 60000.0);
        vec2  at = old * vec2(uScreen) - 0.5, t = fract(at);
        ivec2 b  = ivec2(floor(at));
        vec4  sum = vec4(0.0);
        for (int k = 0; k < 4; ++k) {
            ivec2 c = ivec2(k & 1, k >> 1), q = clamp(b + c, ivec2(0), uScreen - 1);
            vec2  m = texelFetch(uMemory, q, 0).rg;
            if (uSurfaces == 1 && abs(m.r - then) > give * then) continue;
            float g = (c.x == 1 ? t.x : 1.0 - t.x) * (c.y == 1 ? t.y : 1.0 - t.y);
            sum    += vec4(texelFetch(uHistory, q, 0).rgb, 1.0) * g;
            frames += m.g * g;
        }
        lost = sum.a < 1e-3;
        if (!lost) {
            frames /= sum.a;
            had = (uSurfaces == 1 && sum.a < 0.999 ? sum.rgb / sum.a : historyAt(old)) * uHistoryScale;
            lost = any(isnan(had)) || any(isinf(had));
        }
    }
    if (lost) {
        // Begun again: from the mean of its own surface's pixels round it where the picture is light
        // gathered by chance (one pixel's is mostly noise, and it would be kept for many frames).
        vec3 first = uSurfaces == 1 && alike.a > 0.0 ? fromYCoCg(alike.rgb / alike.a) : now.rgb;
        imageStore(uOut, px, vec4(max(first, vec3(0.0)), now.a));
        imageStore(uOutMemory, px, vec4(ahead, 1.0, 0.0, 0.0));
        return;
    }
    vec3  h  = clamp(toYCoCg(max(had, vec3(0.0))), lo, hi), n = toYCoCg(max(now.rgb, vec3(0.0)));
    // (more of the new picture where the pixel moved on the screen: Unreal's TAA goes to 0.2 at 40 px a frame)
    float take = mix(uWeight, max(uWeight, uMovingWeight), clamp(length((old - uv) * vec2(uScreen)) / 40.0, 0.0, 1.0));
    // (and an even share of every frame since the history began, until that is less)
    take = max(take, 1.0 / (frames + 1.0));
    imageStore(uOutMemory, px, vec4(ahead, min(frames + 1.0, kMostFrames), 0.0, 0.0));
    float wn = take / (1.0 + n.x), wh = (1.0 - take) / (1.0 + h.x);
    imageStore(uOut, px, vec4(max(fromYCoCg((n * wn + h * wh) / (wn + wh)), vec3(0.0)), now.a));
}
)";

}  // namespace

TemporalResolve::TemporalResolve() = default;
TemporalResolve::~TemporalResolve() { Shutdown(); }

void TemporalResolve::Shutdown() {
    for (uint32_t* t : {&texture_[0], &texture_[1], &memory_[0], &memory_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    shader_.reset();
    width_ = height_ = 0;
    valid_ = false;
}

bool TemporalResolve::Execute(int width, int height, uint32_t color, uint32_t depth, uint32_t moved, const glm::mat4& viewProj, float preExposure) {
    if (failed_ || width <= 0 || height <= 0 || !color || !depth || !moved) return false;
    if (!shader_) {
        shader_ = std::make_shared<ComputeShader>();
        if (!shader_->LoadFromSource(kResolve)) {
            SE_LOG_ERROR("[temporal resolve] the shader did not build");
            shader_.reset();
            failed_ = true;
            return false;
        }
        shader_->SetLabel("temporal resolve");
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
        for (uint32_t& t : memory_) {
            if (t) glDeleteTextures(1, &t);
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG16F, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        width_ = width, height_ = height, valid_ = false;
    }
    const int prev = cur_;
    cur_           = 1 - cur_;
    shader_->Bind();
    glBindImageTexture(0, texture_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, memory_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG16F);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, color);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texture_[prev]);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, depth);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, moved);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, memory_[prev]);
    glActiveTexture(GL_TEXTURE0);
    shader_->SetInt("uNow", 0), shader_->SetInt("uHistory", 1), shader_->SetInt("uDepth", 2), shader_->SetInt("uMoved", 3), shader_->SetInt("uMemory", 4);
    shader_->SetInt("uSurfaces", surfaces_ ? 1 : 0);
    shader_->SetMat4("uViewProj", viewProj);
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
