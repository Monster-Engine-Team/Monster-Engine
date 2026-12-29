#include "engine/renderer/gi/MirrorRays.h"

#include <string>

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

const char* kMirror = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform image2D uLight;
uniform sampler2D uDepth, uNormal, uMoved;
uniform samplerCube uSky;
uniform int   uHasSky;
uniform float uSkyMips, uSkyScale, uMaxDistance, uPixelScale;
uniform mat4  uInvViewProj;
uniform vec3  uEye;
uniform vec2  uProj;
uniform ivec2 uScreen;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    float depth = texelFetch(uDepth, px, 0).r, rough = texelFetch(uMoved, px, 0).a;
    if (depth >= 0.99999 || rough >= 0.4) return;
    vec3 n = texelFetch(uNormal, px, 0).xyz;
    if (dot(n, n) < 1e-4 || any(isnan(n))) return;
    n = normalize(n);
    vec4  w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p = w.xyz / w.w, d = reflect(normalize(p - uEye), n);
    if (dot(d, n) <= 0.0) return;
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    vec3  o     = p + n * max(2.0 * ahead * uPixelScale, 0.005), light;
    float alpha = rough * rough, dist;
    int   level;
    ivec3 cell;
    if (voxMarchNear(o, d, 1.0e6, 0.0, uMaxDistance, level, cell, dist)) {
        light = voxRadianceCone(level, cell, o + d * (dist + 0.05 * voxSize(level)), d, alpha * dist);
    } else {
        light = voxBack || uHasSky == 0 ? vec3(0.0) : textureLod(uSky, d, rough * uSkyMips).rgb * uSkyScale;
    }
    vec3 soft = imageLoad(uLight, px).rgb;
    imageStore(uLight, px, vec4(mix(max(light, vec3(0.0)), soft, clamp((rough - 0.3) / 0.1, 0.0, 1.0)), 1.0));
}
)";

}  // namespace

void MirrorRays::Trace(const Inputs& in, const VoxelLighting& voxels, uint32_t light) {
    if (failed_ || !voxels.Ready()) return;
    if (!shader_) {
        shader_ = std::make_shared<ComputeShader>();
        if (!shader_->LoadFromSource("#version 430 core\n" + std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl() + kMirror)) {
            SE_LOG_ERROR("[mirror rays] the shader did not build: smooth surfaces show the whole sky");
            failed_ = true;
            return;
        }
        shader_->SetLabel("mirror rays");
    }
    ComputeShader& s = *shader_;
    s.Bind();
    voxels.Bind(s, 6), voxels.BindNear(s, 14);
    glBindImageTexture(0, light, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    const auto picture = [&](const char* name, int unit, GLenum kind, uint32_t texture) {
        glActiveTexture(GL_TEXTURE0 + unit), glBindTexture(kind, texture);
        s.SetInt(name, unit);
    };
    picture("uDepth", 0, GL_TEXTURE_2D, in.Depth), picture("uNormal", 1, GL_TEXTURE_2D, in.Normal), picture("uMoved", 2, GL_TEXTURE_2D, in.Moved);
    picture("uSky", 4, GL_TEXTURE_CUBE_MAP, in.Sky);
    glActiveTexture(GL_TEXTURE0);
    s.SetInt("uHasSky", in.Sky ? 1 : 0), s.SetFloat("uSkyMips", in.SkyMips), s.SetFloat("uSkyScale", in.SkyScale);
    s.SetFloat("uMaxDistance", in.MaxDistance);
    s.SetFloat("uPixelScale", 2.0f / (glm::max(in.Projection[1][1], 1e-6f) * static_cast<float>(in.Height)));
    s.SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    s.SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    s.SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    glUniform2i(glGetUniformLocation(s.GetID(), "uScreen"), in.Width, in.Height);
    s.Dispatch(static_cast<uint32_t>(in.Width + 7) / 8, static_cast<uint32_t>(in.Height + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

}  // namespace se::gi
