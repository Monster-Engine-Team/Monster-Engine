#include "engine/renderer/TemporalResolve.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <string>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

namespace {

// SE_PAIR: two pictures of the same surfaces at once: where each pixel was and whether it is the same surface is worked out once.
const char* kResolve = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
// What the next frame must know of this one's surfaces: how far ahead each is (m; was it the same
// one?) and how many frames its picture has gathered since its history was lost.
// SE_PICTURE: a finished picture (uSurfaces 0) with only what one needs: the frames, no surfaces told apart.
#ifdef SE_PICTURE
layout(r16f, binding = 1) uniform writeonly image2D uOutMemory;
vec4 memoryOf(float ahead, float frames) { return vec4(frames, 0.0, 0.0, 0.0); }
#else
layout(rg16f, binding = 1) uniform writeonly image2D uOutMemory;
vec4 memoryOf(float ahead, float frames) { return vec4(ahead, frames, 0.0, 0.0); }
#endif
uniform sampler2D uNow, uHistory, uDepth, uMoved, uMemory;
#ifdef SE_PAIR
layout(rgba16f, binding = 2) uniform writeonly image2D uOut2;
uniform sampler2D uNow2, uHistory2;
#endif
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
vec3 historyAt(sampler2D from, vec2 uv) {
    vec2 size = vec2(uScreen), at = uv * size, c = floor(at - 0.5) + 0.5, f = at - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2, t0 = (c - 1.0) / size, t3 = (c + 2.0) / size, t12 = (c + w2 / w12) / size;
    vec4 sum = vec4(textureLod(from, vec2(t12.x, t0.y), 0.0).rgb, 1.0) * (w12.x * w0.y)
             + vec4(textureLod(from, vec2(t0.x, t12.y), 0.0).rgb, 1.0) * (w0.x * w12.y)
             + vec4(textureLod(from, vec2(t12.x, t12.y), 0.0).rgb, 1.0) * (w12.x * w12.y)
             + vec4(textureLod(from, vec2(t3.x, t12.y), 0.0).rgb, 1.0) * (w3.x * w12.y)
             + vec4(textureLod(from, vec2(t12.x, t3.y), 0.0).rgb, 1.0) * (w12.x * w3.y);
    return max(sum.rgb / sum.a, vec3(0.0));
}
const float kMostFrames = 64.0;
vec3  worldAt(vec2 uv, float depth) { vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0); return w.xyz / w.w; }
float aheadOf(mat4 m, vec3 p) { return min(dot(vec4(m[0].w, m[1].w, m[2].w, m[3].w), vec4(p, 1.0)), 60000.0); }
// The nine pixels round one: their mean, spread and ends, and the mean of those of its own surface.
struct Around { vec3 m1, m2, lo, hi; vec4 alike; };
Around none() { return Around(vec3(0.0), vec3(0.0), vec3(1e30), vec3(-1e30), vec4(0.0)); }
void take(inout Around a, sampler2D from, ivec2 q, bool same) {
    vec3 c = toYCoCg(max(texelFetch(from, q, 0).rgb, vec3(0.0)));
    a.m1 += c, a.m2 += c * c, a.lo = min(a.lo, c), a.hi = max(a.hi, c);
    if (same) a.alike += vec4(c, 1.0);
}
// Begun again: from the mean of its own surface's pixels round it where the picture is light
// gathered by chance (one pixel's is mostly noise, and it would be kept for many frames).
vec4 begun(Around a, vec4 now) { return vec4(max(uSurfaces == 1 && a.alike.a > 0.0 ? fromYCoCg(a.alike.rgb / a.alike.a) : now.rgb, vec3(0.0)), now.a); }
vec4 mixed(Around a, vec4 now, vec3 had, float share) {
    vec3  m1 = a.m1 / 9.0, dev = sqrt(max(a.m2 / 9.0 - m1 * m1, vec3(0.0)));
    vec3  h  = clamp(toYCoCg(max(had, vec3(0.0))), max(a.lo, m1 - 1.25 * dev), min(a.hi, m1 + 1.25 * dev)), n = toYCoCg(max(now.rgb, vec3(0.0)));
    float wn = share / (1.0 + n.x), wh = (1.0 - share) / (1.0 + h.x);
    return vec4(max(fromYCoCg((n * wn + h * wh) / (wn + wh)), vec3(0.0)), now.a);
}
bool broken(vec3 c) { return any(isnan(c)) || any(isinf(c)); }
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec4  now = texelFetch(uNow, px, 0);
    vec2  uv  = (vec2(px) + 0.5) / vec2(uScreen);
    vec3  own = worldAt(uv, texelFetch(uDepth, px, 0).r);
    float ahead = aheadOf(uViewProj, own);
    bool  start = uHasHistory == 0 || broken(now.rgb);
#ifdef SE_PAIR
    vec4  now2 = texelFetch(uNow2, px, 0);
    start = start || broken(now2.rgb);
#endif
    if (start) {
        imageStore(uOut, px, vec4(max(now.rgb, vec3(0.0)), now.a));
#ifdef SE_PAIR
        imageStore(uOut2, px, vec4(max(now2.rgb, vec3(0.0)), now2.a));
#endif
        imageStore(uOutMemory, px, memoryOf(ahead, 1.0));
        return;
    }
    Around round = none();
#ifdef SE_PAIR
    Around round2 = none();
#endif
    float mid = texelFetch(uDepth, px, 0).r;
    float side[4] = float[4](mid, mid, mid, mid);
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            ivec2 q = clamp(px + ivec2(i, j), ivec2(0), uScreen - 1);
#ifdef SE_PICTURE
            take(round, uNow, q, false);
#else
            float d = texelFetch(uDepth, q, 0).r;
            bool  same = abs((1.0 - d) - (1.0 - mid)) <= 0.02 * max(1.0 - mid, 1e-7);
            take(round, uNow, q, same);
#ifdef SE_PAIR
            take(round2, uNow2, q, same);
#endif
            if (i == 0 && j != 0) side[j < 0 ? 0 : 1] = d;
            if (j == 0 && i != 0) side[i < 0 ? 2 : 3] = d;
#endif
        }
    // (As this pixel's own surface moved. Taken from the nearest surface of the nine, as Unreal does, the
    // pixels beside a moving body went with it and carried a ring of dots round its outline.)
    vec4 was    = uPrevViewProj * vec4(own - texelFetch(uMoved, px, 0).xyz, 1.0);
    vec2 old    = was.xy / max(was.w, 1e-6) * 0.5 + 0.5;
    bool lost   = was.w <= 0.0 || any(lessThan(old, vec2(0.0))) || any(greaterThan(old, vec2(1.0)));
    vec3  had    = vec3(0.0), had2 = vec3(0.0);
    float frames = 0.0;
#ifdef SE_PICTURE
    if (!lost) {
        vec2 at = old * vec2(uScreen) - 0.5, b = floor(at), t = at - b;
        vec4 m  = textureGather(uMemory, (b + 1.0) / vec2(uScreen));  // (left top, right top, right bottom, left bottom)
        frames  = mix(mix(m.w, m.z, t.x), mix(m.x, m.y, t.x), t.y);
        had     = historyAt(uHistory, old) * uHistoryScale;
        lost    = broken(had);
    }
#else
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
        vec3  sum2 = vec3(0.0);
        for (int k = 0; k < 4; ++k) {
            ivec2 c = ivec2(k & 1, k >> 1), q = clamp(b + c, ivec2(0), uScreen - 1);
            vec2  m = texelFetch(uMemory, q, 0).rg;
            if (uSurfaces == 1 && abs(m.r - then) > give * then) continue;
            float g = (c.x == 1 ? t.x : 1.0 - t.x) * (c.y == 1 ? t.y : 1.0 - t.y);
            sum    += vec4(texelFetch(uHistory, q, 0).rgb, 1.0) * g;
            frames += m.g * g;
#ifdef SE_PAIR
            sum2   += texelFetch(uHistory2, q, 0).rgb * g;
#endif
        }
        lost = sum.a < 1e-3;
        if (!lost) {
            frames /= sum.a;
            bool part = uSurfaces == 1 && sum.a < 0.999;
            had  = (part ? sum.rgb / sum.a : historyAt(uHistory, old)) * uHistoryScale;
#ifdef SE_PAIR
            had2 = (part ? sum2 / sum.a : historyAt(uHistory2, old)) * uHistoryScale;
#endif
            lost = broken(had) || broken(had2);
        }
    }
#endif
    if (lost) {
        imageStore(uOut, px, begun(round, now));
#ifdef SE_PAIR
        imageStore(uOut2, px, begun(round2, now2));
#endif
        imageStore(uOutMemory, px, memoryOf(ahead, 1.0));
        return;
    }
    // (more of the new picture where the pixel moved on the screen: Unreal's TAA goes to 0.2 at 40 px a frame)
    float share = mix(uWeight, max(uWeight, uMovingWeight), clamp(length((old - uv) * vec2(uScreen)) / 40.0, 0.0, 1.0));
    // (and an even share of every frame since the history began, until that is less)
    share = max(share, 1.0 / (frames + 1.0));
    imageStore(uOutMemory, px, memoryOf(ahead, min(frames + 1.0, kMostFrames)));
    imageStore(uOut, px, mixed(round, now, had, share));
#ifdef SE_PAIR
    imageStore(uOut2, px, mixed(round2, now2, had2, share));
#endif
}
)";

bool LeanWanted() {
    static const bool wanted = [] {
        const char* v = std::getenv("SE_TAA_LEAN");
        return !v || v[0] != '0';
    }();
    return wanted;
}

}  // namespace

TemporalResolve::TemporalResolve() = default;
TemporalResolve::~TemporalResolve() { Shutdown(); }

void TemporalResolve::Shutdown() {
    for (uint32_t* t : {&texture_[0], &texture_[1], &second_[0], &second_[1], &memory_[0], &memory_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    shader_.reset();
    width_ = height_ = 0;
    valid_ = false;
}

bool TemporalResolve::Execute(int width, int height, uint32_t color, uint32_t depth, uint32_t moved, const glm::mat4& viewProj, float preExposure, uint32_t color2) {
    if (failed_ || width <= 0 || height <= 0 || !color || !depth || !moved) return false;
    const bool picture = !surfaces_ && !color2 && LeanWanted();
    if ((color2 != 0) != pair_ || picture != picture_) Shutdown(), pair_ = color2 != 0, picture_ = picture;
    if (!shader_) {
        shader_ = std::make_shared<ComputeShader>();
        if (!shader_->LoadFromSource(std::string("#version 430 core\n") + (pair_ ? "#define SE_PAIR\n" : "") + (picture_ ? "#define SE_PICTURE\n" : "") + kResolve)) {
            SE_LOG_ERROR("[temporal resolve] the shader did not build");
            shader_.reset();
            failed_ = true;
            return false;
        }
        shader_->SetLabel("temporal resolve");
    }
    if (width != width_ || height != height_ || levels_ != madeLevels_) {
        for (uint32_t* p : {&texture_[0], &texture_[1], &second_[0], &second_[1]}) {
            uint32_t& t = *p;
            if (t) glDeleteTextures(1, &t), t = 0;
            if (!pair_ && (p == &second_[0] || p == &second_[1])) continue;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, levels_, GL_RGBA16F, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels_ > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels_ - 1);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        for (uint32_t& t : memory_) {
            if (t) glDeleteTextures(1, &t);
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 1, picture_ ? GL_R16F : GL_RG16F, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        width_ = width, height_ = height, madeLevels_ = levels_, valid_ = false;
    }
    const int prev = cur_;
    cur_           = 1 - cur_;
    shader_->Bind();
    glBindImageTexture(0, texture_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, memory_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, picture_ ? GL_R16F : GL_RG16F);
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
    if (pair_) {
        glBindImageTexture(2, second_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, color2);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, second_[prev]);
        shader_->SetInt("uNow2", 5), shader_->SetInt("uHistory2", 6);
    }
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
