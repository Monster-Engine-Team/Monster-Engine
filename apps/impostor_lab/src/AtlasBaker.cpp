#include "AtlasBaker.h"

#include <glad/glad.h>

#include <algorithm>
#include <filesystem>
#include <vector>

#include "engine/renderer/RenderCommand.h"
#include "engine/renderer/Texture.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace lab {

namespace {

constexpr size_t kTrianglesAFrame = 40'000'000;  // a batch the driver does not take for a hang
constexpr int    kLargestPhoto    = 4096;        // pixels
constexpr int    kBorderTexels    = 2;           // left free round the model in each picture

constexpr const char* kPhotographVertex = R"(#version 430 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 3) in vec3 a_Tangent;
layout(location = 4) in vec3 a_Bitangent;
uniform mat4 uProject;
out vec3 v_Normal;
out vec3 v_Tangent;
out vec3 v_Bitangent;
out vec2 v_TexCoord;
void main() {
    v_Normal    = a_Normal;
    v_Tangent   = a_Tangent;
    v_Bitangent = a_Bitangent;
    v_TexCoord  = a_TexCoord;
    gl_Position = uProject * vec4(a_Position, 1.0);
}
)";

constexpr const char* kPhotographFragment = R"(#version 430 core
in vec3 v_Normal;
in vec3 v_Tangent;
in vec3 v_Bitangent;
in vec2 v_TexCoord;
uniform sampler2D uColour;
uniform sampler2D uNormals;
uniform int   uHasColour;
uniform int   uHasNormals;
uniform vec3  uTint;
uniform float uCutoff;
uniform vec3  uToEye;
layout(location = 0) out vec4 oColour;
layout(location = 1) out vec4 oNormalDepth;
vec3 ToLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }
vec3 ToSrgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }
void main() {
    vec4 colour = uHasColour == 1 ? texture(uColour, v_TexCoord) : vec4(1.0);
    if (uCutoff > 0.0 && colour.a < uCutoff) discard;
    vec3 n = normalize(v_Normal);
    if (uHasNormals == 1) {
        vec3 bump = texture(uNormals, v_TexCoord).xyz * 2.0 - 1.0;
        vec3 bent = v_Tangent * bump.x + v_Bitangent * bump.y + n * bump.z;
        if (dot(bent, bent) > 1e-6) n = normalize(bent);
    }
    // The side that is seen: a leaf has one face for both.
    if (dot(v_Normal, uToEye) < 0.0) n = -n;
    oColour      = vec4(ToSrgb(ToLinear(colour.rgb) * uTint), 1.0);
    oNormalDepth = vec4(n * 0.5 + 0.5, 1.0 - gl_FragCoord.z);
}
)";

constexpr const char* kWholeTarget = R"(#version 430 core
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The mean of what is covered, its light added up as light.
constexpr const char* kShrinkFragment = R"(#version 430 core
uniform sampler2D uColour;
uniform sampler2D uNormalDepth;
uniform int  uSamples;
uniform vec2 uCorner;
layout(location = 0) out vec4 oColour;
layout(location = 1) out vec4 oNormalDepth;
vec3 ToLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }
vec3 ToSrgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }
void main() {
    ivec2 from = ivec2(gl_FragCoord.xy - uCorner) * uSamples;
    vec3  light = vec3(0.0), normal = vec3(0.0);
    float depth = 0.0, covered = 0.0;
    for (int y = 0; y < uSamples; ++y)
        for (int x = 0; x < uSamples; ++x) {
            vec4 c = texelFetch(uColour, from + ivec2(x, y), 0);
            if (c.a < 0.5) continue;
            vec4 n = texelFetch(uNormalDepth, from + ivec2(x, y), 0);
            light += ToLinear(c.rgb), normal += n.xyz * 2.0 - 1.0, depth += n.a, covered += 1.0;
        }
    oColour      = vec4(0.0);
    oNormalDepth = vec4(0.5);
    if (covered == 0.0) return;
    oColour      = vec4(ToSrgb(light / covered), covered / float(uSamples * uSamples));
    oNormalDepth = vec4(dot(normal, normal) > 1e-6 ? normalize(normal) * 0.5 + 0.5 : vec3(0.5), depth / covered);
}
)";

// The same over a shrunk picture already there: its alpha turned into the distance to the outline of the large one, and, past
// the outline, the colour, normal and depth of the covered sample nearest to the texel, for the filters that read across it.
constexpr const char* kMeasureFragment = R"(#version 430 core
uniform sampler2D uColour;
uniform sampler2D uNormalDepth;
uniform int  uSamples;
uniform int  uReach;
uniform vec2 uCorner;
layout(location = 0) out vec4 oColour;
layout(location = 1) out vec4 oNormalDepth;
vec3 ToLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }
vec3 ToSrgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }
void main() {
    ivec2 from = ivec2(gl_FragCoord.xy - uCorner) * uSamples, size = textureSize(uColour, 0), nearest = ivec2(-1);
    vec2  middle = vec2(from) + 0.5 * float(uSamples);
    int   wide   = uReach * uSamples;
    float covered = 0.0, empty = float(wide), filled = float(wide), texels = 0.0;
    vec3  light = vec3(0.0), normal = vec3(0.0);
    float depth = 0.0;
    for (int y = -wide; y < wide; ++y)
        for (int x = -wide; x < wide; ++x) {
            ivec2 at   = ivec2(middle) + ivec2(x, y);
            bool  out_ = any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, size));
            vec4  c    = out_ ? vec4(0.0) : texelFetch(uColour, at, 0);
            float away = length(vec2(at) + 0.5 - middle);
            if (c.a < 0.5) {
                empty = min(empty, away);
                continue;
            }
            if (away < filled) filled = away, nearest = at;
            if (any(lessThan(at, from)) || any(greaterThanEqual(at, from + uSamples))) continue;
            vec4 n = texelFetch(uNormalDepth, at, 0);
            light += ToLinear(c.rgb), normal += n.xyz * 2.0 - 1.0, depth += n.a, covered += 1.0;
        }
    oColour      = vec4(0.0);
    oNormalDepth = vec4(0.5);
    if (nearest.x < 0) return;
    if (covered == 0.0) {
        vec4 n = texelFetch(uNormalDepth, nearest, 0);
        light = ToLinear(texelFetch(uColour, nearest, 0).rgb), normal = n.xyz * 2.0 - 1.0, depth = n.a, covered = 1.0;
    }
    oColour      = vec4(ToSrgb(light / covered), clamp(0.5 + 0.5 * (empty - filled) / float(wide), 0.0, 1.0));
    oNormalDepth = vec4(dot(normal, normal) > 1e-6 ? normalize(normal) * 0.5 + 0.5 : vec3(0.5), depth / covered);
}
)";

constexpr const char* kShowFragment = R"(#version 430 core
uniform sampler2D uColour;
uniform sampler2D uNormalDepth;
uniform int uView;
uniform int uDistance;
layout(location = 0) out vec4 oColour;
void main() {
    vec4 c = texelFetch(uColour, ivec2(gl_FragCoord.xy), 0);
    vec4 n = texelFetch(uNormalDepth, ivec2(gl_FragCoord.xy), 0);
    float kept = uDistance == 1 ? step(0.5, c.a) : c.a;
    vec3 shown = c.rgb * kept;
    if (uView == 1) shown = n.rgb * kept;
    if (uView == 2) shown = vec3(n.a * kept);
    if (uView == 3) shown = vec3(c.a);
    oColour = vec4(shown, 1.0);
}
)";

// What the bake changes of the context, put back when it ends.
class KeepState {
   public:
    KeepState() {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer_);
        glGetIntegerv(GL_VIEWPORT, viewport_);
        cull_ = glIsEnabled(GL_CULL_FACE), blend_ = glIsEnabled(GL_BLEND), depth_ = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
    }
    ~KeepState() {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer_));
        glViewport(viewport_[0], viewport_[1], viewport_[2], viewport_[3]);
        Set(GL_CULL_FACE, cull_), Set(GL_BLEND, blend_), Set(GL_DEPTH_TEST, depth_);
    }
    KeepState(const KeepState&)            = delete;
    KeepState& operator=(const KeepState&) = delete;

   private:
    static void Set(GLenum what, GLboolean on) { on ? glEnable(what) : glDisable(what); }
    GLint     framebuffer_ = 0, viewport_[4] = {};
    GLboolean cull_ = GL_FALSE, blend_ = GL_FALSE, depth_ = GL_FALSE;
};

void BindPicture(int unit, uint32_t texture) {
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, texture);
    glActiveTexture(GL_TEXTURE0);
}

// A box `half` metres to each side of `center`, seen along -view.toEye, the nearer the less deep.
glm::mat4 Parallel(const ViewFrame& view, const glm::vec3& center, float half) {
    const glm::vec3 rows[3] = {view.right / half, view.up / half, -view.toEye / half};
    glm::mat4       m(1.0f);
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) m[column][row] = rows[row][column];
        m[3][row] = -glm::dot(rows[row], center);
    }
    return m;
}

}  // namespace

void AtlasBaker::Target::Make(int pixels, int count, bool withDepth) {
    Free();
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glGenTextures(count, textures);
    const GLenum drawn[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    for (int i = 0; i < count; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pixels, pixels, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, drawn[i], GL_TEXTURE_2D, textures[i], 0);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    if (withDepth) {
        glGenRenderbuffers(1, &depth);
        glBindRenderbuffer(GL_RENDERBUFFER, depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, pixels, pixels);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    }
    glDrawBuffers(count, drawn);
}

void AtlasBaker::Target::Free() {
    if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
    for (uint32_t& texture : textures)
        if (texture) glDeleteTextures(1, &texture), texture = 0;
    if (depth) glDeleteRenderbuffers(1, &depth);
    framebuffer = depth = 0;
}

AtlasBaker::AtlasBaker()
    : photograph_(std::make_unique<se::Shader>(kPhotographVertex, kPhotographFragment)),
      shrink_(std::make_unique<se::Shader>(kWholeTarget, kShrinkFragment)),
      measure_(std::make_unique<se::Shader>(kWholeTarget, kMeasureFragment)),
      show_(std::make_unique<se::Shader>(kWholeTarget, kShowFragment)) {
    glGenVertexArrays(1, &noVertices_);
}

AtlasBaker::~AtlasBaker() {
    large_.Free(), atlas_.Free(), shown_.Free();
    glDeleteVertexArrays(1, &noVertices_);
}

void AtlasBaker::Start(const TreeModel& tree, const ViewGrid& grid, int atlasPixels, Alpha alpha) {
    const KeepState keep;
    const int       pixelsBefore = pixels_, photoBefore = frame_ * samples_;
    grid_       = grid;
    alpha_      = alpha;
    frame_      = atlasPixels / grid.Side();
    pixels_     = frame_ * grid.Side();
    samples_    = std::clamp(kLargestPhoto / frame_, 1, kSamples);
    half_       = tree.radius * static_cast<float>(frame_) / static_cast<float>(frame_ - 2 * kBorderTexels);
    center_     = tree.center;
    next_       = 0;
    shownTaken_ = -1;
    if (frame_ * samples_ != photoBefore) large_.Make(frame_ * samples_, 2, true);
    if (pixels_ != pixelsBefore) atlas_.Make(pixels_, 2, false), shown_.Make(pixels_, 1, false);
    const float nothing[4] = {0.0f, 0.0f, 0.0f, 0.0f}, middle[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    glBindFramebuffer(GL_FRAMEBUFFER, atlas_.framebuffer);
    glViewport(0, 0, pixels_, pixels_);
    glClearBufferfv(GL_COLOR, 0, nothing);
    glClearBufferfv(GL_COLOR, 1, middle);
}

bool AtlasBaker::Step(const TreeModel& tree) {
    if (Done()) return false;
    const KeepState keep;
    const int       batch = std::max(1, static_cast<int>(kTrianglesAFrame / std::max<size_t>(tree.triangles, 1)));
    for (const int end = std::min(next_ + batch, grid_.Count()); next_ < end; ++next_) {
        const int column = next_ % grid_.Side(), row = next_ / grid_.Side();
        Photograph(tree, grid_.Frame(column, row));
        Shrink(column, row);
    }
    return Done();
}

void AtlasBaker::Photograph(const TreeModel& tree, const ViewFrame& view) {
    const float nothing[4] = {0.0f, 0.0f, 0.0f, 0.0f}, farthest = 1.0f;
    glBindFramebuffer(GL_FRAMEBUFFER, large_.framebuffer);
    glViewport(0, 0, frame_ * samples_, frame_ * samples_);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glClearBufferfv(GL_COLOR, 0, nothing);
    glClearBufferfv(GL_COLOR, 1, nothing);
    glClearBufferfv(GL_DEPTH, 0, &farthest);
    photograph_->bind();
    photograph_->setInt("uColour", 0);
    photograph_->setInt("uNormals", 1);
    photograph_->setMat4("uProject", Parallel(view, center_, half_));
    photograph_->setVec3("uToEye", view.toEye);
    for (const TreePart& part : tree.parts) {
        const se::TextureMaterial& look = *part.look;
        if (look.HasAlbedo()) look.Albedo->Bind(0);
        if (look.HasNormal()) look.Normal->Bind(1);
        photograph_->setInt("uHasColour", look.HasAlbedo() ? 1 : 0);
        photograph_->setInt("uHasNormals", look.HasNormal() ? 1 : 0);
        photograph_->setVec3("uTint", glm::vec3(look.BaseColor));
        photograph_->setFloat("uCutoff", look.AlphaCutoff);
        se::RenderCommand::DrawIndexed(part.mesh.get());
    }
}

void AtlasBaker::Shrink(int column, int row) {
    glBindFramebuffer(GL_FRAMEBUFFER, atlas_.framebuffer);
    glViewport(column * frame_, row * frame_, frame_, frame_);
    glDisable(GL_DEPTH_TEST);
    se::Shader& shader = alpha_ == Alpha::Distance ? *measure_ : *shrink_;
    shader.bind();
    shader.setInt("uColour", 0);
    shader.setInt("uNormalDepth", 1);
    shader.setInt("uSamples", samples_);
    shader.setInt("uReach", kFieldReach);
    shader.setVec2("uCorner", glm::vec2(column, row) * static_cast<float>(frame_));
    BindPicture(0, large_.textures[0]);
    BindPicture(1, large_.textures[1]);
    glBindVertexArray(noVertices_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

uint32_t AtlasBaker::Picture(AtlasView view) {
    if (shownTaken_ == next_ && shownView_ == view) return shown_.textures[0];
    const KeepState keep;
    shownTaken_ = next_, shownView_ = view;
    glBindFramebuffer(GL_FRAMEBUFFER, shown_.framebuffer);
    glViewport(0, 0, pixels_, pixels_);
    glDisable(GL_DEPTH_TEST);
    show_->bind();
    show_->setInt("uColour", 0);
    show_->setInt("uNormalDepth", 1);
    show_->setInt("uView", static_cast<int>(view));
    show_->setInt("uDistance", alpha_ == Alpha::Distance ? 1 : 0);
    BindPicture(0, atlas_.textures[0]);
    BindPicture(1, atlas_.textures[1]);
    glBindVertexArray(noVertices_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, shown_.textures[0]);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    return shown_.textures[0];
}

std::vector<uint8_t> AtlasBaker::Read(int texture) const {
    const KeepState      keep;
    std::vector<uint8_t> rgba(static_cast<size_t>(pixels_) * pixels_ * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, atlas_.framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(texture));
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, pixels_, pixels_, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    return rgba;
}

bool AtlasBaker::Save(const std::string& folder) const {
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    const char* const names[2] = {"atlas_colour.png", "atlas_normal_depth.png"};
    stbi_flip_vertically_on_write(1);
    bool written = true;
    for (int i = 0; i < 2; ++i) {
        const std::string file = (std::filesystem::path(folder) / names[i]).string();
        written                = stbi_write_png(file.c_str(), pixels_, pixels_, 4, Read(i).data(), pixels_ * 4) != 0 && written;
    }
    return written;
}

AtlasCheck AtlasBaker::Check() const {
    const std::vector<uint8_t> rgba = Read(0);
    const int                  covered = alpha_ == Alpha::Distance ? 127 : 0;
    AtlasCheck                 check;
    for (int cell = 0; cell < grid_.Count(); ++cell) {
        const int left = cell % grid_.Side() * frame_, bottom = cell / grid_.Side() * frame_;
        bool      any = false, border = false;
        for (int y = 0; y < frame_; ++y)
            for (int x = 0; x < frame_; ++x) {
                if (rgba[(static_cast<size_t>(bottom + y) * pixels_ + left + x) * 4 + 3] <= covered) continue;
                any = true;
                if (x == 0 || y == 0 || x == frame_ - 1 || y == frame_ - 1) border = true;
            }
        check.empty += any ? 0 : 1;
        check.clipped += border ? 1 : 0;
    }
    return check;
}

}  // namespace lab
