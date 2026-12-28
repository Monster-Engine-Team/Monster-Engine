#include "engine/renderer/RoughGlass.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

namespace {

constexpr int kTile       = 32;  // pixels
constexpr int kTileSpread = 8;   // tiles to each side: 256 pixels, past the reach of all but the widest ways
constexpr int kLeastSize  = 8;   // the smallest picture's height
// The slope of the lobe's farthest way over alpha: twice the median radius's width (0.99, see_through.frag) times its last tap's 2.6.
constexpr float kFarthestWay = 2.6f;

GLuint MakeTexture(GLenum format, int width, int height, int sizes, bool filtered) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLenum channels = format == GL_R32F ? GL_RED : format == GL_RG16F ? GL_RG : GL_RGBA;
    for (int i = 0; i < sizes; ++i) {
        glTexImage2D(GL_TEXTURE_2D, i, static_cast<GLint>(format), std::max(1, width >> i), std::max(1, height >> i), 0, channels, GL_FLOAT, nullptr);
    }
    const GLint far_ = !filtered ? GL_NEAREST : sizes > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, far_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filtered ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, sizes - 1);
    return texture;
}

GLuint MakeFrame(GLuint colour, int size = 0) {
    GLuint frame = 0;
    glGenFramebuffers(1, &frame);
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, size);
    return frame;
}

void Bind(int unit, GLuint texture) {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, texture);
}

// The rectangle at a size `shrink` times smaller, `margin` pixels of the whole picture wider all round.
void ScissorAt(const glm::ivec4& pixels, int shrink, int margin) {
    const int x = std::max(0, (pixels.x - margin) / shrink - 1), y = std::max(0, (pixels.y - margin) / shrink - 1);
    glScissor(x, y, (pixels.x + pixels.z + margin) / shrink + 2 - x, (pixels.y + pixels.w + margin) / shrink + 2 - y);
}

}  // namespace

static void Stamp(const char* name) {  // TMPSTAMP
    static GLuint q[16]; static const char* n[16]; static int at = 0, frames = 0; static double sum[16];
    if (!q[0]) glGenQueries(16, q);
    if (name) { n[at] = name; glQueryCounter(q[at++], GL_TIMESTAMP); return; }
    GLuint64 t[16]; for (int i = 0; i < at; ++i) glGetQueryObjectui64v(q[i], GL_QUERY_RESULT, &t[i]);
    if (++frames > 10) for (int i = 1; i < at; ++i) sum[i] += (t[i] - t[i - 1]) * 1e-6;
    if (frames == 60) { for (int i = 1; i < at; ++i) std::printf("%s %.4f, ", n[i], sum[i] / 50); std::printf("\n"); }
    at = 0;
}
bool RoughGlass::Wanted() {
    static const bool wanted = [] {
        const char* v = std::getenv("SE_GLASS");
        return v && v[0] == '1';
    }();
    return wanted;
}

RoughGlass::~RoughGlass() {
    Release();
    if (vao_) glDeleteVertexArrays(1, &vao_);
}

void RoughGlass::Release() {
    if (!front_) return;
    const GLuint textures[] = {front_, back_, factsDepth_, seen_, wide_, behind_, nearness_, noBack_};
    glDeleteTextures(8, textures);
    glDeleteTextures(2, tile_);
    glDeleteFramebuffers(2, factsFrame_);
    glDeleteFramebuffers(2, seenFrame_);
    glDeleteFramebuffers(2, tileFrame_);
    glDeleteFramebuffers(sizes_, sizeFrame_);
    front_ = 0;
}

bool RoughGlass::MakeTargets(uint32_t width, uint32_t height) {
    if (front_ && width == width_ && height == height_) return true;
    Release();
    width_ = width, height_ = height;
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    front_      = MakeTexture(GL_RGBA32F, w, h, 1, false);
    back_       = MakeTexture(GL_RGBA32F, w, h, 1, false);
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    noBack_     = MakeTexture(GL_RGBA32F, 1, 1, 1, false);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, none);
    seen_       = MakeTexture(GL_RGBA16F, w, h, 1, false);
    wide_       = MakeTexture(GL_RGBA16F, (w + 1) / 2, (h + 1) / 2, 1, false);
    glGenTextures(1, &factsDepth_);
    glBindTexture(GL_TEXTURE_2D, factsDepth_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (int i = 0; i < 2; ++i) {
        factsFrame_[i] = MakeFrame(i == 0 ? front_ : back_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, factsDepth_, 0);
    }
    seenFrame_[0] = MakeFrame(seen_);
    seenFrame_[1] = MakeFrame(wide_);
    for (int i = 0; i < 2; ++i) {
        tile_[i]      = MakeTexture(GL_R32F, (w + kTile - 1) / kTile, (h + kTile - 1) / kTile, 1, false);
        tileFrame_[i] = MakeFrame(tile_[i]);
    }
    sizes_ = 1;
    while (sizes_ < kMostSizes && (h / 2 >> sizes_) >= kLeastSize) ++sizes_;
    behind_   = MakeTexture(GL_RGBA16F, w / 2, h / 2, sizes_, true);
    nearness_ = MakeTexture(GL_RG16F, w / 2, h / 2, sizes_, true);
    const GLenum both[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    bool         whole  = true;
    for (int i = 0; i < sizes_; ++i) {
        sizeFrame_[i] = MakeFrame(behind_, i);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, nearness_, i);
        glDrawBuffers(2, both);
        whole = whole && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }
    if (!whole) SE_LOG_ERROR("[RoughGlass] a frame buffer is not complete");
    return whole;
}

bool RoughGlass::BeginFacts(Facts which, glm::ivec2 size, const glm::ivec4& pixels) {
    if (!MakeTargets(static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y))) return false;
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f}, farthest = 1.0f;
    hasBack_            = which == Facts::Back;
    if (!hasBack_) Stamp("start");
    glBindFramebuffer(GL_FRAMEBUFFER, factsFrame_[hasBack_ ? 1 : 0]);
    glViewport(0, 0, size.x, size.y);
    glEnable(GL_SCISSOR_TEST);
    glScissor(pixels.x, pixels.y, pixels.z, pixels.w);
    glDepthMask(GL_TRUE);
    glClearBufferfv(GL_COLOR, 0, none);
    glClearBufferfv(GL_DEPTH, 0, &farthest);  // (a pane behind the scene is told by see_through.frag: cheaper than a copy of its depth)
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    Stamp("clear");
    if (which == Facts::Front) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_FRONT);
    }
    return true;
}

void RoughGlass::SetView(const Shader& shader, const Inputs& in) const {
    shader.setMat4("uProjection", in.projection);
    shader.setVec2("uPictureSize", glm::vec2(width_, height_));
}

void RoughGlass::FindPanes(const glm::ivec4& pixels) {
    const float none[4] = {1e6f, 0.0f, 0.0f, 0.0f};
    tiles_->bind();
    tiles_->setInt("uSource", 0);
    glViewport(0, 0, static_cast<GLsizei>((width_ + kTile - 1) / kTile), static_cast<GLsizei>((height_ + kTile - 1) / kTile));
    // The nearest in each tile, then in the tiles across, then in those up and down.
    const glm::ivec2 spreads[] = {{0, 0}, {kTileSpread, 0}, {0, kTileSpread}};
    for (int i = 0; i < 3; ++i) {
        tiles_->setInt("uAcross", spreads[i].x);
        tiles_->setInt("uUp", spreads[i].y);
        Bind(0, i == 0 ? front_ : tile_[(i + 1) % 2]);
        glBindFramebuffer(GL_FRAMEBUFFER, tileFrame_[i % 2]);
        glDisable(GL_SCISSOR_TEST);
        glClearBufferfv(GL_COLOR, 0, none);
        glEnable(GL_SCISSOR_TEST);
        ScissorAt(pixels, kTile, i == 0 ? 0 : kTileSpread * kTile);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
}

// How far past the panes, in pixels, what they show is looked for.
int RoughGlass::Margin(const Inputs& in) const {
    const float focal = 0.5f * in.projection[1][1] * static_cast<float>(height_);
    return static_cast<int>(std::min(kFarthestWay * in.alpha * focal, static_cast<float>(width_)));
}

void RoughGlass::BuildPyramid(const Inputs& in) {
    const int margin = Margin(in);
    pyramid_->bind();
    SetView(*pyramid_, in);
    pyramid_->setInt("uPicture", 0);
    pyramid_->setInt("uDepth", 1);
    pyramid_->setInt("uPaneTiles", 2);
    Bind(2, tile_[0]);
    for (int i = 0; i < sizes_; ++i) {
        Bind(0, i == 0 ? in.picture : behind_);
        Bind(1, i == 0 ? in.depth : nearness_);
        if (i > 0) {  // (only the size before is read while this one is drawn)
            for (const GLenum unit : {GL_TEXTURE0, GL_TEXTURE1}) {
                glActiveTexture(unit);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, i - 1);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, i - 1);
            }
        }
        pyramid_->setInt("uFirst", i == 0 ? 1 : 0);
        glBindFramebuffer(GL_FRAMEBUFFER, sizeFrame_[i]);
        glViewport(0, 0, std::max(1, static_cast<int>(width_ / 2) >> i), std::max(1, static_cast<int>(height_ / 2) >> i));
        ScissorAt(in.pixels, 2 << i, margin);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    for (const GLuint texture : {behind_, nearness_}) {
        Bind(0, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, sizes_ - 1);
    }
}

bool RoughGlass::Execute(const Inputs& in) {
    if (!front_ || in.pixels.z <= 0 || in.pixels.w <= 0) return false;
    if (!through_) {
        const auto load = [](const char* name) {
            return Shader::CreateFromFiles("assets/shaders/lens/lens_triangle.vert", std::string("assets/shaders/glass/") + name);
        };
        tiles_ = load("pane_tiles.frag"), pyramid_ = load("behind_pyramid.frag"), through_ = load("see_through.frag");
        glGenVertexArrays(1, &vao_);
    }
    if (!tiles_ || !pyramid_ || !through_ || !through_->getID()) return false;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(vao_);
    if (in.alpha > 0.0f) {
        Stamp("facts");
        FindPanes(in.pixels);
        Stamp("tiles");
        BuildPyramid(in);
        Stamp("pyramid");
    }
    SeeThrough(in, true);
    Stamp("half");
    SeeThrough(in, false);
    Stamp("full");
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glCopyImageSubData(seen_, GL_TEXTURE_2D, 0, in.pixels.x, in.pixels.y, 0, in.picture, GL_TEXTURE_2D, 0, in.pixels.x, in.pixels.y, 0, in.pixels.z, in.pixels.w, 1);
    Stamp("copy");
    Stamp(nullptr);
    return true;
}

void RoughGlass::SeeThrough(const Inputs& in, bool half) {
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    glBindFramebuffer(GL_FRAMEBUFFER, seenFrame_[half ? 1 : 0]);
    glEnable(GL_SCISSOR_TEST);
    if (half) {
        glViewport(0, 0, static_cast<GLsizei>((width_ + 1) / 2), static_cast<GLsizei>((height_ + 1) / 2));
        ScissorAt(in.pixels, 2, 2);  // (a texel more all round than is drawn: read between texels)
        glClearBufferfv(GL_COLOR, 0, none);
        if (in.alpha <= 0.0f) return;
    } else {
        glViewport(0, 0, static_cast<GLsizei>(width_), static_cast<GLsizei>(height_));
        glScissor(in.pixels.x, in.pixels.y, in.pixels.z, in.pixels.w);
    }
    through_->bind();
    SetView(*through_, in);
    through_->setFloat("uLastSize", static_cast<float>(sizes_ - 1));
    const struct {
        const char* name;
        GLuint      texture;
    } read[] = {{"uFront", front_}, {"uBack", BackTexture()}, {"uPicture", in.picture}, {"uDepth", in.depth}, {"uBehind", behind_}, {"uNearness", nearness_}, {"uWide", half ? 0u : wide_}};
    // The pixels the pyramid was built of.
    const glm::vec4 p(in.pixels);
    const float     margin = static_cast<float>(Margin(in));
    through_->setVec4("uBuilt", glm::vec4(p.x - margin, p.y - margin, p.x + p.z + margin, p.y + p.w + margin));
    through_->setInt("uHalf", half ? 1 : 0);
    int unit = 0;
    for (const auto& r : read) {
        through_->setInt(r.name, unit);
        Bind(unit++, r.texture);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

}  // namespace se
