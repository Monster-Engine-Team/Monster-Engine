#include "engine/renderer/gi/ReferenceViews.h"

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/SplitCascades.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

const char* kReferenceView = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D   uDepth, uNormal;
uniform samplerCube uSky;
uniform mat4  uInvViewProj;
uniform ivec2 uScreen;
uniform int   uView, uHasSky, uRaysEach;
uniform float uSkyLod, uSkyScale, uMaxDistance, uMaxRay, uPixelScale;
shared vec3  sSum[64];
shared float sCount[64];
vec3 skyLight(vec3 d) { return uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0); }
struct Met {
    bool  any1;  // it met something: at `at` m
    float at;
    vec3  light;  // what it takes there or, where it met nothing, the sky's
    bool  held;   // the voxels have that surface
    bool  back;   // it came out through the back of one
};
Met byShapes(vec3 o, vec3 d) {
    Met   m     = Met(false, uMaxDistance, vec3(0.0), true, false);
    float mover = voxMover(o, d, 0.0, uMaxDistance);
    int   shape;
    float t = closestStaticShape(o, d, uMaxDistance, shape);
    if (mover < t) return Met(true, mover, voxMoverGlow(), true, false);  // (a mover sends only what it glows: voxRadiance)
    if (shape < 0) {
        m.light = skyLight(d);
        return m;
    }
    vec3 p = o + d * t;
    m.any1 = true, m.at = t, m.held = voxHeldAt(p, occNormal(uOccShapes[shape], p), m.light);
    return m;
}
Met byVoxels(vec3 o, vec3 d) {
    Met   m = Met(false, uMaxDistance, vec3(0.0), true, false);
    int   k;
    ivec3 c;
    float t;
    voxBack = false;
    m.any1  = voxMarchNear(o, d, 1.0e6, 0.0, uMaxDistance, k, c, t);
    m.back  = voxBack;
    if (m.any1) m.at = t, m.light = voxRadiance(k, c, d);
    else if (!voxBack) m.light = skyLight(d);
    return m;
}
// One ray's part of the view, and what it counts for.
vec4 told(vec3 o, vec3 d, float ahead) {
    if (uView == 34) return vec4(byShapes(o, d).light, 1.0);
    Met v = byVoxels(o, d);
    if (uView == 35) return vec4(v.light, 1.0);
    if (uView == 41) return vec4(v.light * min(uMaxRay / max(max(v.light.r, max(v.light.g, v.light.b)), 1e-6), 1.0), 1.0);
    if (uView <= 38) return v.at > splitEnds(uView - 36, ahead) ? vec4(v.light, 1.0) : vec4(0.0);
    Met  s    = byShapes(o, d);
    bool open = !v.any1 && !v.back;
    if (uView == 39) return vec4(!s.any1 && !open ? 1.0 : 0.0, s.any1 ? 0.0 : 1.0, s.any1 && open ? 1.0 : 0.0, 1.0);
    float cell = voxSize(voxLevelAt(o + d * s.at));
    return vec4(s.held ? 0.0 : 1.0, s.any1 && v.any1 && abs(s.at - v.at) > 1.5 * cell ? 1.0 : 0.0, v.back ? 1.0 : 0.0, 1.0);
}
void main() {
    uint  lane = gl_LocalInvocationIndex;
    ivec2 px   = min(ivec2(gl_WorkGroupID.xy) * 8 + 4, uScreen - 1);
    float depth = texelFetch(uDepth, px, 0).r;
    vec3  n     = texelFetch(uNormal, px, 0).xyz, sum = vec3(0.0);
    float count = 0.0;
    if (depth < 0.99999 && dot(n, n) > 1e-4 && !any(isnan(n))) {
        n = normalize(n);
        vec4  w     = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
        float ahead = 1.0 / w.w;
        vec3  o     = w.xyz / w.w + n * max(2.0 * ahead * uPixelScale, 0.005);
        vec3  u = normalize(abs(n.z) < 0.9 ? cross(n, vec3(0.0, 0.0, 1.0)) : cross(n, vec3(1.0, 0.0, 0.0))), v = cross(n, u);
        uint  seed  = pcg(uint(px.x) + pcg(uint(px.y)));
        vec2  shift = vec2(float(seed & 0xFFFFu), float(seed >> 16u)) / 65536.0;
        for (int i = 0; i < uRaysEach; ++i) {  // (the plastic number's sequence, turned another way in each tile)
            float at = float(int(lane) + 64 * i);
            vec2  r  = fract(shift + at * vec2(0.7548776662, 0.5698402910));
            float a = 6.2831853 * r.x, s = sqrt(r.y);
            vec4  t = told(o, normalize(u * (s * cos(a)) + v * (s * sin(a)) + n * sqrt(max(1.0 - r.y, 1e-6))), ahead);
            if (!any(isnan(t)) && !any(isinf(t))) sum += t.rgb, count += t.a;
        }
    }
    sSum[lane] = sum, sCount[lane] = count;
    memoryBarrierShared();
    barrier();
    sum = vec3(0.0), count = 0.0;
    for (int i = 0; i < 64; ++i) sum += sSum[i], count += sCount[i];
    ivec2 mine = ivec2(gl_GlobalInvocationID.xy);
    if (all(lessThan(mine, uScreen))) imageStore(uOut, mine, vec4(sum / max(count, 1.0), 1.0));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& common) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl() + VoxelLighting::ShapesGlsl() + common +
                                SplitCascades::RaysGlsl() + kReferenceView)) {
        SE_LOG_ERROR("[reference views] the shader did not build");
        return nullptr;
    }
    shader->SetLabel("reference views");
    return shader;
}

}  // namespace

bool ReferenceViews::Draw(int view, const Inputs& in, const std::string& common, const VoxelLighting* voxels, const SplitCascades* cascades) {
    const bool shapes = view == kTrueShapes || view == kOpening || view == kMisses, past = view >= kPastFirst && view <= kPastThird;
    if (!voxels || !voxels->Ready() || (shapes && !voxels->HasTrueShapes()) || (past && !cascades)) return false;
    if (!shader_ && !(shader_ = Make(common))) return false;
    ComputeShader& shader = *shader_;
    shader.Bind();
    voxels->Bind(shader, 6), voxels->BindNear(shader, 8), voxels->BindTrueShapes(shader);
    if (cascades) cascades->BindLast(shader);
    const auto bind = [&](const char* name, int unit, GLenum kind, uint32_t texture) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(kind, texture);
        shader.SetInt(name, unit);
    };
    bind("uDepth", 0, GL_TEXTURE_2D, in.Depth), bind("uNormal", 1, GL_TEXTURE_2D, in.Normal), bind("uSky", 4, GL_TEXTURE_CUBE_MAP, in.Sky);
    shader.SetInt("uView", view), shader.SetInt("uHasSky", in.Sky ? 1 : 0), shader.SetInt("uRaysEach", kRays / 64);
    shader.SetFloat("uSkyLod", in.SkyLod), shader.SetFloat("uSkyScale", in.SkyScale);
    shader.SetFloat("uMaxDistance", in.MaxDistance), shader.SetFloat("uMaxRay", in.MaxRay), shader.SetFloat("uPixelScale", in.PixelScale);
    shader.SetMat4("uInvViewProj", in.InvViewProj);
    glUniform2i(glGetUniformLocation(shader.GetID(), "uScreen"), in.Width, in.Height);
    glBindImageTexture(0, in.Out, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    shader.Dispatch((in.Width + 7) / 8, (in.Height + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE0);
    return true;
}

}  // namespace se::gi
