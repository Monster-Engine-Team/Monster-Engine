#include "engine/renderer/gi/ShortRangeAo.h"

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"

namespace se::gi {

namespace {

// Each pixel's short range AO (Lumen's ScreenSpaceShortRangeAOCS with its horizon search, the
// ground-truth AO of Jimenez et al. 2016): in two slices of the view round the pixel, each at a random
// turn, the highest horizon on either side among three samples out to two probe tiles (nearer at the
// start, by the square of the step); a sample nearer the eye or further than Inputs::Reject of the
// depth counts toward the lowest horizon by how far; the cosine-weighted share of the slice above the
// horizons.
const char* kShortAo = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uNormal;
uniform mat4  uView, uInvProj;
uniform ivec2 uScreen;
uniform float uReach, uReject;
uniform int   uOn;
vec3 viewAt(vec2 uv) {
    vec4 v = uInvProj * vec4(uv * 2.0 - 1.0, textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0, 1.0);
    return v.xyz / v.w;
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  wn    = textureLod(uNormal, uv, 0.0).xyz;
    if (uOn == 0 || depth >= 0.99999 || dot(wn, wn) < 1e-4 || any(isnan(wn))) { imageStore(uOut, px, vec4(1.0)); return; }
    vec3  P     = viewAt(uv);
    float ahead = -P.z;
    vec3  V     = -normalize(P);
    vec3  N     = normalize(mat3(uView) * normalize(wn));
    float invFg = 1.0 / (ahead * uReject);
    float ign   = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))));
    vec2  rnd   = fract(vec2(ign) + float(uFrame % 64u) * vec2(0.618034, 0.754878) + vec2(0.0, 0.5));
    float vis   = 0.0;
    const float kSlices = 2.0, kSteps = 3.0;
    for (float s = 0.0; s < kSlices; s += 1.0) {
        float phi   = (s + rnd.x) / kSlices * kPi;
        vec3  dir   = vec3(cos(phi), sin(phi), 0.0);
        vec3  ortho = dir - dot(dir, V) * V;
        vec3  axis  = normalize(cross(ortho, V));
        vec3  pn    = N - axis * dot(N, axis);
        float pl    = length(pn);
        float cosN  = clamp(dot(pn, V) / max(pl, 1e-6), 0.0, 1.0);
        float na    = sign(dot(ortho, pn)) * acos(cosN);
        float low0 = cos(na + 0.5 * kPi), low1 = cos(na - 0.5 * kPi);
        float h0 = low0, h1 = low1;
        for (float k = 0.0; k < kSteps; k += 1.0) {
            float f   = (k + fract(rnd.y + (s + k * kSteps) * 0.618034)) / kSteps;
            vec2  off = (f * f * uReach + 1.0) * dir.xy;
            for (int side = 0; side < 2; ++side) {
                vec2 q = (vec2(px) + 0.5 + (side == 0 ? off : -off)) / vec2(uScreen);
                if (any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0)))) continue;
                vec3  delta = viewAt(q) - P;
                float c     = dot(delta / max(length(delta), 1e-6), V);
                float low   = side == 0 ? low0 : low1;
                c = mix(c, low, clamp(abs(delta.z) * invFg, 0.0, 1.0));
                if (side == 0) h0 = max(h0, c); else h1 = max(h1, c);
            }
        }
        float a0 = -acos(clamp(h1, -1.0, 1.0)), a1 = acos(clamp(h0, -1.0, 1.0));
        float arc0 = (cosN + 2.0 * a0 * sin(na) - cos(2.0 * a0 - na)) / 4.0;
        float arc1 = (cosN + 2.0 * a1 * sin(na) - cos(2.0 * a1 - na)) / 4.0;
        vis += pl * (arc0 + arc1);
    }
    imageStore(uOut, px, vec4(clamp(vis / kSlices, 0.03, 1.0)));
}
)";

}  // namespace

bool ShortRangeAo::Init(const std::string& common) {
    shader_ = std::make_shared<ComputeShader>();
    if (!shader_->LoadFromSource("#version 430 core\n" + common + kShortAo)) {
        SE_LOG_ERROR("[screen probes] the short range AO shader did not build");
        shader_.reset();
        return false;
    }
    shader_->SetLabel("screen probes: short range AO");
    return true;
}

void ShortRangeAo::Resize(int width, int height) {
    if (texture_ && width == width_ && height == height_) return;
    if (texture_) glDeleteTextures(1, &texture_);
    width_ = width, height_ = height;
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void ShortRangeAo::Release() {
    if (texture_) glDeleteTextures(1, &texture_);
    texture_ = 0;
    shader_.reset();
}

void ShortRangeAo::Trace(const Inputs& in) {
    ComputeShader& s = *shader_;
    s.Bind();
    glBindImageTexture(0, texture_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, in.Depth);
    glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, in.Normal);
    s.SetInt("uDepth", 0), s.SetInt("uNormal", 1);
    s.SetMat4("uView", in.View);
    s.SetMat4("uInvProj", glm::inverse(in.Projection));
    s.SetFloat("uReach", in.Reach);
    s.SetFloat("uReject", in.Reject);
    s.SetInt("uOn", in.On ? 1 : 0);
    glUniform1ui(glGetUniformLocation(s.GetID(), "uFrame"), in.Frame);
    glUniform2i(glGetUniformLocation(s.GetID(), "uScreen"), width_, height_);
    s.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

}  // namespace se::gi
