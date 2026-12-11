#include "engine/renderer/Impostor.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/LodModel.h"
#include "engine/renderer/RenderCommand.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

constexpr float kTau = 6.28318530718f;

// Each picture: the model drawn flat (no light), its colour and its normal in the picture's frame.
constexpr const char* kBakeVertex = R"(#version 330 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
uniform mat4 uProject;
out vec3 v_Normal;
out vec2 v_TexCoord;
void main() {
    v_Normal    = a_Normal;
    v_TexCoord  = a_TexCoord;
    gl_Position = uProject * vec4(a_Position, 1.0);
}
)";

constexpr const char* kBakeFragment = R"(#version 330 core
in vec3 v_Normal;
in vec2 v_TexCoord;
uniform sampler2D uAlbedo;
uniform int   uHasAlbedo;
uniform vec3  uBase;
uniform float uCutoff;
uniform int   uTwoSided;
uniform vec3  uRight, uUp, uToEye;
layout(location = 0) out vec4 oColour;
layout(location = 1) out vec4 oNormal;
void main() {
    vec4 c = uHasAlbedo == 1 ? texture(uAlbedo, v_TexCoord) : vec4(1.0);
    if (uCutoff > 0.0 && c.a < uCutoff) discard;
    vec3 n = normalize(v_Normal);
    vec3 t = vec3(dot(n, uRight), dot(n, uUp), dot(n, uToEye));
    // A leaf seen from its back is lit from that side (as the scene draws it, two-sided).
    if (uTwoSided == 1 && t.z < 0.0) t = -t;
    oColour = vec4(c.rgb * uBase, 1.0);
    oNormal = vec4(normalize(t) * 0.5 + 0.5, 1.0);
}
)";

// The direction a view's picture is taken from (towards the eye, in the model's frame).
glm::vec3 ViewDirection(int view, int views) {
    const float a = kTau * static_cast<float>(view) / static_cast<float>(views);
    return {std::sin(a), 0.0f, std::cos(a)};
}

}  // namespace

std::shared_ptr<Impostor> Impostor::Bake(const LodModel& model, const ImpostorOptions& o) {
    SE_LOAD_SCOPE("Impostor::Bake");
    const glm::vec3 lo = model.Min(), hi = model.Max();
    if (model.Parts().empty() || !(hi.y > lo.y)) return nullptr;
    auto            imp    = std::shared_ptr<Impostor>(new Impostor());
    const int       views  = std::clamp(o.views, 4, 64);
    const glm::vec2 axis(0.5f * (lo.x + hi.x), 0.5f * (lo.z + hi.z));
    const float     half   = std::max(0.5f * glm::length(glm::vec2(hi.x - lo.x, hi.z - lo.z)), 1e-3f);  // (round the axis: the box's corner)
    const float     height = hi.y - lo.y;
    const int       cols   = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(views))));
    const int       rows   = (views + cols - 1) / cols;
    const int       cellW  = std::clamp(o.cellWidth, 32, 1024);
    const int       cellH  = std::clamp(static_cast<int>(std::lround(cellW * height / (2.0f * half))), 32, 4 * cellW);
    const int       W = cols * cellW, H = rows * cellH;
    imp->views_ = views;
    imp->texel_ = 2.0f * half / static_cast<float>(cellW);
    imp->half_  = half;
    imp->axis_  = axis;

    // ---- The pictures ----
    GLint previousFramebuffer = 0, previousViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    const GLboolean culled = glIsEnabled(GL_CULL_FACE), blended = glIsEnabled(GL_BLEND), depthTested = glIsEnabled(GL_DEPTH_TEST);
    GLuint fbo = 0, targets[2] = {0, 0}, depth = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(2, targets);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, targets[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, targets[i], 0);
    }
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    const GLenum drawn[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, drawn);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    std::vector<uint8_t> colour, normal;
    if (complete) {
        SE_LOAD_SCOPE("Impostor: pictures drawn and read back");
        glViewport(0, 0, W, H);
        const float clearColour[4] = {0.0f, 0.0f, 0.0f, 0.0f}, clearNormal[4] = {0.5f, 0.5f, 1.0f, 0.0f}, clearDepth = 1.0f;
        glClearBufferfv(GL_COLOR, 0, clearColour);
        glClearBufferfv(GL_COLOR, 1, clearNormal);
        glClearBufferfv(GL_DEPTH, 0, &clearDepth);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        Shader bake(kBakeVertex, kBakeFragment);
        bake.bind();
        bake.setInt("uAlbedo", 0);
        for (int v = 0; v < views; ++v) {
            glViewport((v % cols) * cellW, (v / cols) * cellH, cellW, cellH);
            const glm::vec3 e = ViewDirection(v, views), right(e.z, 0.0f, -e.x), up(0.0f, 1.0f, 0.0f);
            const glm::vec3 A(axis.x, lo.y, axis.y);
            // Orthographic, along -e: across from -half to half, up from the foot to the top, the
            // nearer to the eye the less deep.
            glm::mat4 P(0.0f);
            P[0][0] = right.x / half, P[1][0] = right.y / half, P[2][0] = right.z / half, P[3][0] = -glm::dot(A, right) / half;
            P[0][1] = 0.0f, P[1][1] = 2.0f / height, P[2][1] = 0.0f, P[3][1] = -2.0f * lo.y / height - 1.0f;
            P[0][2] = -e.x / half, P[1][2] = 0.0f, P[2][2] = -e.z / half, P[3][2] = glm::dot(A, e) / half;
            P[3][3] = 1.0f;
            bake.setMat4("uProject", P);
            bake.setVec3("uRight", right), bake.setVec3("uUp", up), bake.setVec3("uToEye", e);
            for (const LodModel::Part& part : model.Parts()) {
                if (part.levels.empty() || !part.levels[0].mesh) continue;
                const TextureMaterial* m = part.look.get();
                const bool hasAlbedo     = m && m->HasAlbedo();
                if (hasAlbedo) m->Albedo->Bind(0);
                bake.setInt("uHasAlbedo", hasAlbedo ? 1 : 0);
                bake.setVec3("uBase", m ? glm::vec3(m->BaseColor) : glm::vec3(0.7f));
                bake.setFloat("uCutoff", hasAlbedo ? m->AlphaCutoff : 0.0f);
                bake.setInt("uTwoSided", m && m->TwoSided ? 1 : 0);
                RenderCommand::DrawIndexed(part.levels[0].mesh.get());
            }
        }
        colour.resize(static_cast<size_t>(W) * H * 4), normal.resize(colour.size());
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, colour.data());
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, normal.data());
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(2, targets);
    glDeleteRenderbuffers(1, &depth);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    if (culled) glEnable(GL_CULL_FACE);
    if (blended) glEnable(GL_BLEND);
    if (!depthTested) glDisable(GL_DEPTH_TEST);
    if (!complete) {
        SE_LOG_ERROR("Impostor: the pictures' framebuffer ({}x{}) is not complete", W, H);
        return nullptr;
    }

    // ---- Its look: the colour as a cut-out (its mips keep their cover), the normals mipmapped ----
    auto look          = std::make_shared<TextureMaterial>();
    look->Albedo       = Texture::CreateCutoutFromPixels(std::move(colour), W, H, o.cutoff, "impostor", false);
    look->AlphaCutoff  = o.cutoff;
    look->Translucency = o.translucency;
    look->RoughnessFactor = o.roughness;
    look->MetallicFactor  = 0.0f;
    {
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, normal.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, 0);
        look->Normal = std::make_shared<Texture>();
        look->Normal->SetFromGLHandle(id, W, H, 4, "impostor normals");
    }
    if (!look->Albedo) return nullptr;
    look->Shading          = TextureMaterial::kShadingImpostor;
    look->ShadingParams[0] = glm::vec4(axis.x, axis.y, half, lo.y);
    look->ShadingParams[1] = glm::vec4(hi.y, static_cast<float>(cols), static_cast<float>(rows), static_cast<float>(views));
    imp->look_             = look;

    // ---- The card: x across (-1..1), y up (0..1); placed and turned by the shader ----
    {
        float    v[4 * 8] = {-1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0, 1, 1, 1, -1, 1, 0, 0, 0, 1, 0, 1};
        uint32_t i[6]     = {0, 1, 2, 0, 2, 3};
        auto     vb       = std::make_shared<VertexBuffer>(v, static_cast<uint32_t>(sizeof(v)));
        vb->SetLayout(BufferLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}, {ShaderDataType::Float2, "a_TexCoord"}}));
        auto ib = std::make_shared<IndexBuffer>(i, 6u);
        auto va = std::make_shared<VertexArray>();
        va->AddVertexBuffer(vb);
        va->SetIndexBuffer(ib);
        va->SetLocalBounds(lo, hi);  // (where the card can be, turned any way: the model's box)
        imp->card_ = va;
    }
    SE_LOG_INFO("Impostor: {} views, {}x{} atlas, a texel {:.1f} cm", views, W, H, imp->texel_ * 100.0f);
    return imp;
}

void Impostor::Choose(const glm::mat4& transform, const glm::vec3& eye, int& a, int& b, float& share) const {
    const glm::vec3 foot  = glm::vec3(transform * glm::vec4(axis_.x, 0.0f, axis_.y, 1.0f));
    glm::vec3       local = glm::inverse(glm::mat3(transform)) * (eye - foot);
    float           f     = std::atan2(local.x, local.z) / kTau * static_cast<float>(views_);
    if (f < 0.0f) f += static_cast<float>(views_);
    const int whole = static_cast<int>(std::floor(f));
    a     = ((whole % views_) + views_) % views_;
    b     = (a + 1) % views_;
    share = f - static_cast<float>(whole);
}

}  // namespace se
