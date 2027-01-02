#include "engine/ui/native/render/UICanvas2D.h"
#include "engine/ui/native/font/UIFontManager.h"
#include "engine/ui/native/font/UIFont.h"
#include "engine/Log.h"

#include <glad/glad.h>
#include <stb_image.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace se::ui {

namespace {

// 2D shader for UI rendering. The mode rides on each vertex (shape.w), so flat shapes, rounded
// shapes, images and glyphs share one batch as long as they need the same texture.
const char* kVertexShader = R"(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aShape;
layout(location = 4) in vec4 aBox;

out vec2 vUV;
out vec4 vColor;
out vec4 vShape;
out vec4 vBox;
out vec2 vPixel;

uniform mat4 uProjection;

void main() {
    gl_Position = uProjection * vec4(aPos, 0.0, 1.0);
    vUV = aUV;
    vColor = aColor;
    vShape = aShape;
    vBox = aBox;
    vPixel = aPos;
}
)";

const char* kFragmentShader = R"(
#version 330 core
in vec2 vUV;
in vec4 vColor;
in vec4 vShape;
in vec4 vBox;
in vec2 vPixel;

out vec4 FragColor;

uniform sampler2D uTexture;
uniform int  uCutCount;       // UICuts
uniform vec4 uCutRows[8];
uniform vec4 uCutCorners[4];

void main() {
    int mode = int(vShape.w + 0.5);
    if (mode == 2) {
        // Glyph: the atlas' red channel is its coverage.
        FragColor = vec4(vColor.rgb, vColor.a * texture(uTexture, vUV).r);
    } else if (mode == 1) {
        FragColor = texture(uTexture, vUV) * vColor;
    } else if (mode == 3) {
        // Rounded box: signed distance in pixels from its edge, one pixel of coverage across it.
        vec2  q = abs(vUV) - vShape.xy + vShape.z;
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - vShape.z;
        float cover = clamp(0.5 - d, 0.0, 1.0);
        if (vBox.z > 0.0) cover *= clamp(0.5 + d + vBox.z, 0.0, 1.0);
        vec4 fill = vBox.w > 0.5 ? texture(uTexture, vBox.xy) * vColor : vColor;
        FragColor = vec4(fill.rgb, fill.a * cover);
    } else if (mode == 4) {
        FragColor = vBox.w > 0.5 ? texture(uTexture, vBox.xy) * vColor : vColor;
    } else {
        FragColor = vColor;
    }
    for (int i = 0; i < uCutCount; ++i) {
        vec4  x = uCutRows[i * 2], y = uCutRows[i * 2 + 1];
        float r = uCutCorners[i].x;
        vec2  q = abs(vec2(dot(x.xyz, vec3(vPixel, 1.0)), dot(y.xyz, vec3(vPixel, 1.0)))) - vec2(x.w, y.w) + r;
        FragColor.a *= clamp(0.5 - length(max(q, 0.0)) - min(max(q.x, q.y), 0.0) + r, 0.0, 1.0);
    }
}
)";

constexpr float kModeFlat = 0.0f, kModeTexture = 1.0f, kModeGlyph = 2.0f, kModeRounded = 3.0f, kModeHard = 4.0f;

}  // namespace

UICanvas2D& UICanvas2D::Get() {
    static UICanvas2D instance;
    return instance;
}

UICanvas2D::UICanvas2D() {
    transformStack_.push_back(glm::mat3(1.0f));
}

UICanvas2D::~UICanvas2D() {
    ShutdownResources();
}

void UICanvas2D::InitializeResources() {
    if (initialized_) return;

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glGenBuffers(1, &ebo_);

    glBindVertexArray(vao_);

    vertexCapacity_ = 4096;
    indexCapacity_  = 6144;
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(UIVertex) * vertexCapacity_, nullptr, GL_DYNAMIC_DRAW);

    UIVertex::Describe();

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint32_t) * indexCapacity_, nullptr, GL_DYNAMIC_DRAW);

    glBindVertexArray(0);

    auto compileShader = [](const char* source, GLenum type) -> uint32_t {
        uint32_t shader = glCreateShader(type);
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);

        int success;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        if (!success) {
            char log[512];
            glGetShaderInfoLog(shader, 512, nullptr, log);
            SE_LOG_ERROR("UICanvas2D shader compile error: {}", log);
        }
        return shader;
    };

    uint32_t vs = compileShader(kVertexShader, GL_VERTEX_SHADER);
    uint32_t fs = compileShader(kFragmentShader, GL_FRAGMENT_SHADER);

    shaderProgram_ = glCreateProgram();
    glAttachShader(shaderProgram_, vs);
    glAttachShader(shaderProgram_, fs);
    glLinkProgram(shaderProgram_);

    int success;
    glGetProgramiv(shaderProgram_, GL_LINK_STATUS, &success);
    if (!success) {
        char log[512];
        glGetProgramInfoLog(shaderProgram_, 512, nullptr, log);
        SE_LOG_ERROR("UICanvas2D shader link error: {}", log);
    }

    glDeleteShader(vs);
    glDeleteShader(fs);

    initialized_ = true;
    SE_LOG_INFO("UICanvas2D resources initialized");
}

void UICanvas2D::ShutdownResources() {
    if (!initialized_) return;

    for (auto& [path, texture] : textureCache_)
        if (texture.id != 0) glDeleteTextures(1, &texture.id);
    textureCache_.clear();

    glDeleteProgram(shaderProgram_);
    glDeleteBuffers(1, &vbo_);
    glDeleteBuffers(1, &ebo_);
    glDeleteVertexArrays(1, &vao_);

    shaderProgram_ = 0;
    vbo_ = 0;
    ebo_ = 0;
    vao_ = 0;
    vertexCapacity_ = 0;
    indexCapacity_  = 0;

    initialized_ = false;
    SE_LOG_INFO("UICanvas2D resources shutdown");
}

std::vector<uint8_t> UICanvas2D::ReadImage(const std::string& path, glm::ivec2& size) {
    // The engine's texture loaders leave stb's flip switch on, and it is shared. Ask for it on as
    // well, so the result never depends on what was read before, then put the rows back in order:
    // the canvas samples v = 0 at the top of a rect.
    stbi_set_flip_vertically_on_load(true);
    int w = 0, h = 0, channels = 0;
    unsigned char* pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);
    if (!pixels) return {};
    const size_t row = size_t(w) * 4;
    std::vector<uint8_t> image(row * size_t(h));
    for (int y = 0; y < h; ++y) std::copy_n(pixels + size_t(h - 1 - y) * row, row, image.data() + size_t(y) * row);
    stbi_image_free(pixels);
    size = {w, h};
    return image;
}

uint32_t UICanvas2D::LoadTexture(const std::string& path, glm::ivec2* size) {
    if (!initialized_) InitializeResources();
    auto it = textureCache_.find(path);
    if (it == textureCache_.end()) {
        LoadedTexture texture;
        glm::ivec2 pictureSize{0};
        const std::vector<uint8_t> pixels = ReadImage(path, pictureSize);
        if (!pixels.empty()) {
            const int w = pictureSize.x, h = pictureSize.y;
            glGenTextures(1, &texture.id);
            glBindTexture(GL_TEXTURE_2D, texture.id);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glGenerateMipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            texture.size = {w, h};
        } else {
            SE_LOG_ERROR("UICanvas2D: cannot read image {}", path);
        }
        it = textureCache_.emplace(path, texture).first;  // (a failed read is kept too: not retried every frame)
    }
    if (size) *size = it->second.size;
    return it->second.id;
}

void UICanvas2D::ForgetTextures() {
    for (auto& [path, texture] : textureCache_)
        if (texture.id != 0) glDeleteTextures(1, &texture.id);
    textureCache_.clear();
}

void UICanvas2D::BeginFrame() {
    if (!initialized_) {
        InitializeResources();
    }
    
    // Only clear main commands, NOT overlays
    if (!isInOverlayMode_) {
        commands_.clear();
    }
    currentZIndex_ = 0;
    
    // Reset transform stack
    transformStack_.clear();
    transformStack_.push_back(glm::mat3(1.0f));
    
    // Reset scissor stack
    scissorStack_.clear();
}

void UICanvas2D::EndFrame() {
    if (isInOverlayMode_) {
        // Cache overlay commands separately
        cachedOverlayCommands_ = overlayCommands_;
    } else {
        // Sort and cache main commands
        SortCommands();
        cachedCommands_ = commands_;
    }
    isDirty_ = false;
}

void UICanvas2D::BeginOverlay() {
    if (!initialized_) {
        InitializeResources();
    }
    
    isInOverlayMode_ = true;
    overlayCommands_.clear();
    currentZIndex_ = 10000;  // High Z-index for overlays
    
    // Reset transform stack
    transformStack_.clear();
    transformStack_.push_back(glm::mat3(1.0f));
    
    // Reset scissor stack
    scissorStack_.clear();
}

void UICanvas2D::EndOverlay() {
    // Cache overlay commands
    cachedOverlayCommands_ = overlayCommands_;
    isInOverlayMode_ = false;
}

void UICanvas2D::ClearOverlays() {
    overlayCommands_.clear();
    cachedOverlayCommands_.clear();
}

void UICanvas2D::Render() {
    if (cachedCommands_.empty() && cachedOverlayCommands_.empty()) return;
    BeginDrawing();
    glBindVertexArray(vao_);
    RenderCommands(cachedCommands_);
    RenderCommands(cachedOverlayCommands_);  // on top, always last
    EndDrawing();
}

void UICanvas2D::Take(UIGeometry& taken, const UICutsPtr& cuts) {
    taken.Clear();
    takenCuts_    = cuts;
    taken_        = &taken;
    takenScissor_ = {0, 0, -1, 0};
    batchTexture_ = UIGeometry::kAnyTexture;
    RenderCommands(commands_);
    taken_ = nullptr;
    commands_.clear();
}

void UICanvas2D::Draw(UIRetainedMesh& mesh) {
    BeginDrawing();
    mesh.Draw(viewportSize_.y, shaderProgram_);
    EndDrawing();
}

void UICanvas2D::BeginDrawing() {
    glEnable(GL_BLEND);
    // (What is opaque stays so: an editor shows the picture in a panel.)
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    glUseProgram(shaderProgram_);

    glm::mat4 projection = glm::ortho(0.0f, viewportSize_.x, viewportSize_.y, 0.0f, -1.0f, 1.0f);
    glUniformMatrix4fv(glGetUniformLocation(shaderProgram_, "uProjection"), 1, GL_FALSE, &projection[0][0]);
    glUniform1i(glGetUniformLocation(shaderProgram_, "uTexture"), 0);
    glUniform1i(glGetUniformLocation(shaderProgram_, "uCutCount"), 0);
    glActiveTexture(GL_TEXTURE0);
    batchTexture_ = 0;
    glBindTexture(GL_TEXTURE_2D, 0);
}

void UICanvas2D::EndDrawing() {
    glBindVertexArray(0);
    glUseProgram(0);

    glEnable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
}

void UICanvas2D::AddQuad(const UIVertex (&corners)[4]) {
    if (taken_) {
        const float mode    = corners[0].shape.w;
        const bool  picture = mode == kModeTexture || mode == kModeGlyph || corners[0].box.w > 0.5f;
        taken_->vertices.insert(taken_->vertices.end(), corners, corners + 4);
        taken_->textures.push_back(picture ? batchTexture_ : UIGeometry::kAnyTexture);
        taken_->scissors.push_back(takenScissor_);
        taken_->cuts.push_back(takenCuts_);
        return;
    }
    const uint32_t base = static_cast<uint32_t>(batchVertices_.size());
    batchVertices_.insert(batchVertices_.end(), corners, corners + 4);
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) batchIndices_.push_back(base + i);
}

void UICanvas2D::PushQuad(const glm::vec2 (&corners)[4], const glm::vec2 (&uvs)[4], const glm::vec4& color, const glm::vec4& shape) {
    UIVertex quad[4];
    for (int i = 0; i < 4; ++i) quad[i] = {corners[i], uvs[i], color, shape};
    AddQuad(quad);
}

void UICanvas2D::PushBox(const struct DrawBox& b, const glm::mat3& transform) {
    // The shape is measured in pixels, so that its edge is one pixel soft at any scale.
    const glm::vec2 scale{glm::length(glm::vec2(transform[0])), glm::length(glm::vec2(transform[1]))};
    if (scale.x < 1e-5f || scale.y < 1e-5f || b.rect.z <= 0.0f || b.rect.w <= 0.0f) return;
    if (b.part.z <= b.part.x || b.part.w <= b.part.y) return;
    UseTexture(b.textureId ? b.textureId : batchTexture_);
    const glm::vec2 half   = glm::vec2(b.rect.z, b.rect.w) * scale * 0.5f;
    const float     least  = std::min(scale.x, scale.y);
    const float     radius = std::min(b.radius * least, std::min(half.x, half.y));
    // An uncut side grows a pixel for the soft edge; a cut one is straight.
    const glm::vec2 grow = b.hard ? glm::vec2(0.0f) : 1.0f / (glm::vec2(b.rect.z, b.rect.w) * scale);
    const float     x[2] = {b.part.x <= 0.0f ? -grow.x : b.part.x, b.part.z >= 1.0f ? 1.0f + grow.x : b.part.z};
    const float     y[2] = {b.part.y <= 0.0f ? -grow.y : b.part.y, b.part.w >= 1.0f ? 1.0f + grow.y : b.part.w};
    UIVertex        quad[4];
    for (int i = 0; i < 4; ++i) {
        const glm::vec2 at{x[i == 1 || i == 2], y[i >= 2]};
        const glm::vec3 corner = transform * glm::vec3(b.rect.x + at.x * b.rect.z, b.rect.y + at.y * b.rect.w, 1.0f);
        const glm::vec2 uv     = glm::mix(glm::vec2(b.uvRect), glm::vec2(b.uvRect.z, b.uvRect.w), at);
        quad[i] = {glm::vec2(corner), (at * 2.0f - 1.0f) * half, b.color, {half.x, half.y, radius, b.hard ? kModeHard : kModeRounded},
                   {uv.x, uv.y, b.line * least, b.textureId ? 1.0f : 0.0f}};
    }
    AddQuad(quad);
}

void UICanvas2D::UseTexture(uint32_t textureId) {
    if (textureId == batchTexture_) return;
    if (!taken_) FlushBatch();
    batchTexture_ = textureId;
    if (taken_) return;
    glBindTexture(GL_TEXTURE_2D, textureId);
}

void UICanvas2D::RenderCommands(const std::vector<DrawCommand>& commands) {
    batchVertices_.clear();
    batchIndices_.clear();

    for (const auto& cmd : commands) {
        switch (cmd.type) {
            case DrawCommandType::RECT_FILLED: {
                const auto& r = cmd.rectFilled;
                if (r.cornerRadius <= 0.0f) {
                    PushQuad({{r.rect.x, r.rect.y}, {r.rect.x + r.rect.z, r.rect.y}, {r.rect.x + r.rect.z, r.rect.y + r.rect.w}, {r.rect.x, r.rect.y + r.rect.w}},
                             {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, r.color, {0, 0, 0, kModeFlat});
                    break;
                }
                // Rounded: the quad grows a pixel each way so the coverage ramp is not cut off.
                const glm::vec2 half{0.5f * r.rect.z, 0.5f * r.rect.w}, mid{r.rect.x + half.x, r.rect.y + half.y};
                const float     radius = std::min(r.cornerRadius, std::min(half.x, half.y)), g = 1.0f;
                const glm::vec2 e      = half + g;
                PushQuad({mid + glm::vec2(-e.x, -e.y), mid + glm::vec2(e.x, -e.y), mid + glm::vec2(e.x, e.y), mid + glm::vec2(-e.x, e.y)},
                         {{-e.x, -e.y}, {e.x, -e.y}, {e.x, e.y}, {-e.x, e.y}}, r.color, {half.x, half.y, radius, kModeRounded});
                break;
            }

            case DrawCommandType::CIRCLE: {
                // Filled only (an outline circle is not drawn).
                const auto& c = cmd.circle;
                if (!c.filled || c.radius <= 0.0f) break;
                const float e = c.radius + 1.0f;
                PushQuad({c.center + glm::vec2(-e, -e), c.center + glm::vec2(e, -e), c.center + glm::vec2(e, e), c.center + glm::vec2(-e, e)},
                         {{-e, -e}, {e, -e}, {e, e}, {-e, e}}, c.color, {c.radius, c.radius, c.radius, kModeRounded});
                break;
            }

            case DrawCommandType::BOX:
                PushBox(cmd.box, cmd.transform);
                break;

            case DrawCommandType::TEXTURE: {
                const auto& t = cmd.texture;
                if (t.textureId == 0) break;
                UseTexture(t.textureId);
                PushQuad({{t.rect.x, t.rect.y}, {t.rect.x + t.rect.z, t.rect.y}, {t.rect.x + t.rect.z, t.rect.y + t.rect.w}, {t.rect.x, t.rect.y + t.rect.w}},
                         {{t.uvRect.x, t.uvRect.y}, {t.uvRect.z, t.uvRect.y}, {t.uvRect.z, t.uvRect.w}, {t.uvRect.x, t.uvRect.w}}, t.modulate,
                         {0, 0, 0, kModeTexture});
                break;
            }

            case DrawCommandType::SCISSOR_PUSH: {
                const auto& s = cmd.scissor;
                if (taken_) {
                    takenScissor_ = glm::max(glm::ivec4(s.rect), glm::ivec4(INT_MIN, INT_MIN, 0, 0));
                    break;
                }
                FlushBatch();
                glEnable(GL_SCISSOR_TEST);
                glScissor(static_cast<int>(s.rect.x), static_cast<int>(viewportSize_.y - s.rect.y - s.rect.w), std::max(0, static_cast<int>(s.rect.z)),
                          std::max(0, static_cast<int>(s.rect.w)));
                break;
            }

            case DrawCommandType::SCISSOR_POP: {
                if (taken_) {
                    takenScissor_ = {0, 0, -1, 0};
                    break;
                }
                FlushBatch();
                glDisable(GL_SCISSOR_TEST);
                break;
            }

            case DrawCommandType::LINE: {
                const auto& l = cmd.line;
                glm::vec2 dir = l.to - l.from;
                const float len = glm::length(dir);
                if (len > 0.0001f) dir /= len;
                const glm::vec2 perp = glm::vec2(-dir.y, dir.x) * (l.width * 0.5f);
                PushQuad({l.from - perp, l.from + perp, l.to + perp, l.to - perp}, {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, l.color, {0, 0, 0, kModeFlat});
                break;
            }

            case DrawCommandType::TEXT: {
                auto& fontMgr = UIFontManager::Get();
                if (!fontMgr.IsInitialized()) break;
                auto font = fontMgr.GetFont(cmd.textFontId, cmd.textFontSize);
                if (!font) break;

                // (Glyphs are rasterized into the atlas on first use, which may grow it and so move
                // every glyph's coordinates: all of them are made first, then read, then bound.)
                for (size_t i = 0; i < cmd.textContent.size();) font->GetGlyph(NextCodepoint(cmd.textContent, i));
                const bool placed  = cmd.textUnit != 0.0f;  // by the transform, below
                float       cursorX = placed ? 0.0f : cmd.textPosition.x;
                const float cursorY = (placed ? 0.0f : cmd.textPosition.y) + font->GetAscender();
                struct Quad {
                    float x, y, w, h, u0, v0, u1, v1;
                };
                std::vector<Quad> quads;
                quads.reserve(cmd.textContent.size());
                for (size_t i = 0; i < cmd.textContent.size();) {
                    const UIGlyph& glyph = font->GetGlyph(NextCodepoint(cmd.textContent, i));
                    if (glyph.valid)
                        quads.push_back({cursorX + glyph.bearingX, cursorY - glyph.bearingY, static_cast<float>(glyph.width), static_cast<float>(glyph.height),
                                         glyph.u0, glyph.v0, glyph.u1, glyph.v1});
                    cursorX += placed ? glyph.exactAdvance : static_cast<float>(glyph.advance);
                }
                UseTexture(font->GetAtlasTextureId());
                if (placed) {
                    const glm::mat3& m      = cmd.transform;
                    glm::vec2        origin = glm::vec2(m * glm::vec3(cmd.textPosition, 1.0f));
                    // Upright letters at their own size sit on whole pixels: they are sharp there.
                    glm::vec2 right = glm::vec2(m[0]) * cmd.textUnit, down = glm::vec2(m[1]) * cmd.textUnit;
                    const bool sharp = std::abs(right.x - 1.0f) < 0.06f && std::abs(right.y) < 1e-4f && std::abs(down.y - 1.0f) < 0.06f;
                    if (sharp) origin = glm::round(origin), down = {0.0f, 1.0f};
                    const auto at = [&](float x, float y) { return origin + right * x + down * y; };
                    for (Quad q : quads) {
                        if (sharp) q.x = std::round(q.x * right.x) / right.x, q.w /= right.x;
                        PushQuad({at(q.x, q.y), at(q.x + q.w, q.y), at(q.x + q.w, q.y + q.h), at(q.x, q.y + q.h)},
                                 {{q.u0, q.v0}, {q.u1, q.v0}, {q.u1, q.v1}, {q.u0, q.v1}}, cmd.textColor, {0, 0, 0, kModeGlyph});
                    }
                    break;
                }
                for (const Quad& q : quads)
                    PushQuad({{q.x, q.y}, {q.x + q.w, q.y}, {q.x + q.w, q.y + q.h}, {q.x, q.y + q.h}}, {{q.u0, q.v0}, {q.u1, q.v0}, {q.u1, q.v1}, {q.u0, q.v1}},
                             cmd.textColor, {0, 0, 0, kModeGlyph});
                break;
            }

            default:
                break;
        }
    }

    FlushBatch();
}

void UICanvas2D::FlushBatch() {
    if (batchIndices_.empty()) return;
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    if (batchVertices_.size() > vertexCapacity_) {
        vertexCapacity_ = batchVertices_.size() * 2;
        glBufferData(GL_ARRAY_BUFFER, sizeof(UIVertex) * vertexCapacity_, nullptr, GL_DYNAMIC_DRAW);
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, batchVertices_.size() * sizeof(UIVertex), batchVertices_.data());
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
    if (batchIndices_.size() > indexCapacity_) {
        indexCapacity_ = batchIndices_.size() * 2;
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint32_t) * indexCapacity_, nullptr, GL_DYNAMIC_DRAW);
    }
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, batchIndices_.size() * sizeof(uint32_t), batchIndices_.data());
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(batchIndices_.size()), GL_UNSIGNED_INT, nullptr);
    batchVertices_.clear();
    batchIndices_.clear();
}

void UICanvas2D::SortCommands() {
    std::stable_sort(commands_.begin(), commands_.end(), 
        [](const DrawCommand& a, const DrawCommand& b) {
            return a.zIndex < b.zIndex;
        });
}

void UICanvas2D::PushTransform(const glm::mat3& transform) {
    glm::mat3 combined = transformStack_.back() * transform;
    transformStack_.push_back(combined);
}

void UICanvas2D::PopTransform() {
    if (transformStack_.size() > 1) {
        transformStack_.pop_back();
    }
}

glm::mat3 UICanvas2D::GetCurrentTransform() const {
    return transformStack_.back();
}

void UICanvas2D::DrawRect(const glm::vec4& rect, const glm::vec4& color, float lineWidth) {
    // Draw 4 lines forming a rectangle outline
    DrawLine({rect.x, rect.y}, {rect.x + rect.z, rect.y}, color, lineWidth);
    DrawLine({rect.x + rect.z, rect.y}, {rect.x + rect.z, rect.y + rect.w}, color, lineWidth);
    DrawLine({rect.x + rect.z, rect.y + rect.w}, {rect.x, rect.y + rect.w}, color, lineWidth);
    DrawLine({rect.x, rect.y + rect.w}, {rect.x, rect.y}, color, lineWidth);
}

void UICanvas2D::DrawRectFilled(const glm::vec4& rect, const glm::vec4& color, float cornerRadius) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::RECT_FILLED;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.rectFilled.rect = rect;
    cmd.rectFilled.color = color;
    cmd.rectFilled.cornerRadius = cornerRadius;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::DrawTexture(uint32_t textureId, const glm::vec4& rect, const glm::vec4& uvRect, const glm::vec4& modulate) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::TEXTURE;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.texture.textureId = textureId;
    cmd.texture.rect = rect;
    cmd.texture.uvRect = uvRect;
    cmd.texture.modulate = modulate;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::DrawNinePatch(uint32_t textureId, const glm::vec4& rect, const glm::vec4& sourceRect, const glm::vec4& margins, const glm::vec4& modulate) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::NINE_PATCH;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.ninePatch.textureId = textureId;
    cmd.ninePatch.rect = rect;
    cmd.ninePatch.sourceRect = sourceRect;
    cmd.ninePatch.margins = margins;
    cmd.ninePatch.modulate = modulate;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::DrawText(const std::string& text, const glm::vec2& position, const glm::vec4& color, uint32_t fontId, float fontSize) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::TEXT;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.textContent = text;
    cmd.textPosition = position;
    cmd.textColor = color;
    cmd.textFontId = fontId;
    cmd.textFontSize = fontSize;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::DrawBox(const struct DrawBox& box) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::BOX;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.box = box;
    (isInOverlayMode_ ? overlayCommands_ : commands_).push_back(std::move(cmd));
}

void UICanvas2D::DrawTextIn(const std::string& text, const glm::vec2& position, const glm::vec4& color, uint32_t fontId, float pixels, float unit) {
    if (text.empty()) return;
    DrawText(text, position, color, fontId, pixels);
    (isInOverlayMode_ ? overlayCommands_ : commands_).back().textUnit = unit;
}

void UICanvas2D::DrawLine(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color, float width) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::LINE;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.line.from = from;
    cmd.line.to = to;
    cmd.line.color = color;
    cmd.line.width = width;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::DrawCircle(const glm::vec2& center, float radius, const glm::vec4& color, bool filled) {
    DrawCommand cmd;
    cmd.type = DrawCommandType::CIRCLE;
    cmd.zIndex = currentZIndex_;
    cmd.transform = GetCurrentTransform();
    cmd.circle.center = center;
    cmd.circle.radius = radius;
    cmd.circle.color = color;
    cmd.circle.filled = filled;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::PushScissor(const glm::vec4& rect) {
    scissorStack_.push_back(rect);
    
    DrawCommand cmd;
    cmd.type = DrawCommandType::SCISSOR_PUSH;
    cmd.scissor.rect = rect;
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::PopScissor() {
    if (!scissorStack_.empty()) {
        scissorStack_.pop_back();
    }
    
    // Back to the rectangle that was cut to before, if any.
    DrawCommand cmd;
    cmd.type = scissorStack_.empty() ? DrawCommandType::SCISSOR_POP : DrawCommandType::SCISSOR_PUSH;
    if (!scissorStack_.empty()) cmd.scissor.rect = scissorStack_.back();
    
    if (isInOverlayMode_) {
        overlayCommands_.push_back(std::move(cmd));
    } else {
        commands_.push_back(std::move(cmd));
    }
}

void UICanvas2D::SetViewport(float width, float height) {
    viewportSize_ = {width, height};
}

}  // namespace se::ui
