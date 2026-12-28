#include "engine/renderer/LensFlare.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "engine/Shader.h"
#include "engine/renderer/LensSystem.h"

namespace se {

namespace {

constexpr int   kGhosts = 12, kLights = 6;     // drawn at most: of the lens's pairs, of the picture's tiles
constexpr int   kSmall = 8, kGhostShrink = 4;  // how much smaller the lights are looked for, and the ghosts drawn
constexpr int   kLensTexels = 6;               // a ghost's row: see lens_ghosts.vert
constexpr float kFrameWidth = 36.0f;           // millimetres, the film the lens was made for; the picture's width is this
const glm::ivec2 kTiles(16, 9);
constexpr float kSunRadius = 0.00465f;         // radians, half of 0.533 degrees

GLuint MakeTexture(GLenum format, glm::ivec2 size, const float* texels = nullptr) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), size.x, size.y, 0, GL_RGBA, GL_FLOAT, texels);
    const GLint filter = format == GL_RGBA32F ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

void Bind(int unit, GLuint texture) {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, texture);
}

}  // namespace

// A disc of radiance E / solid angle covers solid angle x P00 x P11 / 4 of the picture: the angle drops out.
LensFlare::Sun LensFlare::Sun::Of(const glm::vec3& towards, const glm::vec3& onGround, const glm::mat4& view, const glm::mat4& projection, uint32_t depth) {
    Sun             sun;
    const glm::vec3 seen = glm::mat3(view) * towards;
    if (seen.z > -0.01f) return sun;
    const glm::vec4 clip = projection * glm::vec4(seen, 1.0f);
    const glm::vec2 scale(projection[0][0], projection[1][1]);
    sun.place  = glm::vec2(clip) / clip.w * 0.5f + 0.5f;
    sun.radius = 0.5f * kSunRadius * scale;
    sun.light  = onGround * (0.25f * scale.x * scale.y);
    sun.depth  = depth;
    return sun;
}

bool LensFlare::Wanted() {
    static const bool wanted = [] {
        const char* v = std::getenv("SE_LENS_FLARE");
        return v && v[0] == '1';
    }();
    return wanted;
}

LensFlare::~LensFlare() {
    Release();
    if (lens_) glDeleteTextures(1, &lens_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
}

void LensFlare::Release() {
    for (Target& t : steps_) {
        if (!t.frame) continue;
        glDeleteFramebuffers(1, &t.frame);
        glDeleteTextures(t.textures[1] ? 2 : 1, t.textures);
        t = {};
    }
}

void LensFlare::MakeTargets(glm::ivec2 size) {
    Release();
    size_ = size;
    const glm::ivec2 sizes[kSteps]   = {glm::max(size / kSmall, 1), kTiles, {kLights, 1}, glm::max(size / kGhostShrink, 1)};
    const GLenum     formats[kSteps] = {GL_RGBA16F, GL_RGBA32F, GL_RGBA32F, GL_RGBA16F};
    const GLenum     both[]          = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    for (int i = 0; i < kSteps; ++i) {
        Target&   t     = steps_[i];
        const int count = formats[i] == GL_RGBA32F ? 2 : 1;
        t.size          = sizes[i];
        glGenFramebuffers(1, &t.frame);
        for (int c = 0; c < count; ++c) {
            t.textures[c] = MakeTexture(formats[i], t.size);
            glBindFramebuffer(GL_FRAMEBUFFER, t.frame);
            glFramebufferTexture2D(GL_FRAMEBUFFER, both[c], GL_TEXTURE_2D, t.textures[c], 0);
        }
        glDrawBuffers(count, both);
    }
}

void LensFlare::MakeLens(float iris) {
    iris_                               = iris;
    const LensSystem             lens   = LensSystem::DoubleGauss(iris);
    const std::vector<LensGhost> ghosts = lens.Ghosts(0.5f * kFrameWidth, kGhosts);
    focal_ = lens.FocalLength(), pupil_ = lens.PupilHalfWidth(), ghostCount_ = static_cast<int>(ghosts.size());
    std::vector<glm::vec4> texels;
    for (const LensGhost& g : ghosts) {
        texels.emplace_back(g.onSensor[0], g.onSensor[1], static_cast<float>(g.openingCount), 0.0f);
        texels.emplace_back(g.passed, 0.0f);
        for (const LensGhost::Opening& o : g.openings) texels.emplace_back(o.fromHeight, o.fromSlope, o.halfWidth, o.iris ? 1.0f : 0.0f);
    }
    if (lens_) glDeleteTextures(1, &lens_);
    lens_ = MakeTexture(GL_RGBA32F, {kLensTexels, ghostCount_}, &texels[0].x);
}

bool LensFlare::Prepare(const Inputs& in) {
    if (!vao_) {
        const std::string folder = "assets/shaders/lens/";
        find_   = Shader::CreateFromFiles(folder + "lens_triangle.vert", folder + "lens_lights.frag");
        ghosts_ = Shader::CreateFromFiles(folder + "lens_ghosts.vert", folder + "lens_ghosts.frag");
        add_    = Shader::CreateFromFiles(folder + "lens_add.vert", folder + "lens_add.frag");
        glGenVertexArrays(1, &vao_);
    }
    if (!find_ || !ghosts_ || !add_ || !find_->getID() || !ghosts_->getID() || !add_->getID()) return false;
    if (in.size != size_) MakeTargets(in.size);
    const float iris = std::clamp(in.iris, 0.1f, 1.0f);
    if (iris != iris_) MakeLens(iris);
    return true;
}

void LensFlare::Begin(const Target& target) const {
    glBindFramebuffer(GL_FRAMEBUFFER, target.frame);
    glViewport(0, 0, target.size.x, target.size.y);
}

void LensFlare::FindLights(const Inputs& in) {
    find_->bind();
    find_->setInt("uSource", 0);
    find_->setInt("uPlaces", 1);
    find_->setInt("uAdapted", 1);
    find_->setVec2("uTexel", 1.0f / glm::vec2(in.size));
    find_->setVec4("uExposure", glm::vec4(in.exposure.scale, in.exposure.adapted ? in.exposure.key : 0.0f, in.exposure.least, in.exposure.most));
    find_->setFloat("uThreshold", in.threshold);
    find_->setInt("uLights", kLights);
    find_->setInt("uDepth", 2);
    find_->setVec2("uSunPlace", in.sun.place);
    find_->setVec2("uSunRadius", in.sun.radius);
    find_->setVec3("uSunLight", in.sun.depth ? in.sun.light : glm::vec3(0.0f));
    find_->setInt("uPicture", 3);
    Bind(3, in.picture);
    Bind(2, in.sun.depth);
    const uint32_t reads[3][2] = {{in.picture, in.exposure.adapted}, {steps_[0].textures[0], 0}, {steps_[1].textures[0], steps_[1].textures[1]}};
    for (int i = 0; i < 3; ++i) {
        Begin(steps_[i]);
        find_->setInt("uStep", i);
        Bind(1, reads[i][1]);
        Bind(0, reads[i][0]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
}

void LensFlare::DrawGhosts(const Inputs& in) {
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float height  = kFrameWidth * static_cast<float>(in.size.y) / static_cast<float>(in.size.x);
    Begin(steps_[3]);
    glClearBufferfv(GL_COLOR, 0, none);
    ghosts_->bind();
    ghosts_->setInt("uLight", 0);
    ghosts_->setInt("uPlace", 1);
    ghosts_->setInt("uLens", 2);
    ghosts_->setInt("uLights", kLights);
    ghosts_->setInt("uBlades", in.blades);
    ghosts_->setVec2("uFrame", glm::vec2(kFrameWidth, height));
    ghosts_->setFloat("uFocal", focal_);
    ghosts_->setFloat("uPixel", kFrameWidth / static_cast<float>(steps_[3].size.x));
    // As a photograph has it, nothing made up: `intensity` 1 is a real lens's ghosts.
    // A light's share of the picture, times this, over a ghost's magnification squared: its light there.
    ghosts_->setVec3("uGain", in.tint * (in.intensity * kFrameWidth * height / (3.14159265f * pupil_ * pupil_)));
    Bind(2, lens_);
    Bind(1, steps_[2].textures[1]);
    Bind(0, steps_[2].textures[0]);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, kLights * ghostCount_);
}

void LensFlare::AddTo(const Inputs& in) {
    glBindFramebuffer(GL_FRAMEBUFFER, in.target);
    glViewport(0, 0, in.targetSize.x, in.targetSize.y);
    add_->bind();
    add_->setInt("uLight", 0);
    add_->setInt("uGhosts", 1);
    Bind(1, steps_[3].textures[0]);
    Bind(0, steps_[2].textures[0]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
}

void LensFlare::Execute(const Inputs& in) {
    if (!Prepare(in) || ghostCount_ == 0) return;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glBindVertexArray(vao_);
    FindLights(in);
    DrawGhosts(in);
    AddTo(in);
    glBindVertexArray(0);
}

}  // namespace se
