#include "engine/ui/native/NativeUiRenderer.h"

#include "engine/Log.h"
#include "engine/core/Project.h"
#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <system_error>
#include <vector>

namespace se::ui {

namespace {

constexpr const char* kUiFontPath = "assets/fonts/Roboto-Regular.ttf";
constexpr ImWchar kUiLatin1GlyphRanges[] = {0x0020, 0x00FF, 0};

constexpr const char* kUiVertexSource = R"(#version 330 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
layout(location = 2) in vec4 a_Color;
uniform mat4 u_Projection;
out vec2 v_TexCoord;
out vec4 v_Color;
void main() {
    v_TexCoord = a_TexCoord;
    v_Color = a_Color;
    gl_Position = u_Projection * vec4(a_Position.xy, 0.0, 1.0);
}
)";

constexpr const char* kUiFragmentSource = R"(#version 330 core
in vec2 v_TexCoord;
in vec4 v_Color;
uniform sampler2D u_Atlas;
out vec4 o_Color;
void main() {
    float coverage = texture(u_Atlas, v_TexCoord).r;
    float alpha = v_Color.a * coverage;
    o_Color = vec4(v_Color.rgb * alpha, alpha);  // premultiplied alpha
}
)";

uint32_t CompileUiShader(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        SE_LOG_ERROR("NativeUiRenderer shader compile failed: {}", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

size_t NextPow2(size_t value) {
    size_t v = std::max<size_t>(1, value);
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    if constexpr (sizeof(size_t) == 8) {
        v |= v >> 32;
    }
    v++;
    return v;
}

uint32_t DecodeUtf8Codepoint(const char*& cursor, const char* end) {
    if (cursor >= end) return 0;

    const unsigned char first = static_cast<unsigned char>(*cursor++);
    if (first < 0x80) return first;

    // 2-byte sequence
    if ((first & 0xE0u) == 0xC0u) {
        if (cursor >= end) return static_cast<uint32_t>('?');
        const unsigned char c1 = static_cast<unsigned char>(*cursor++);
        if ((c1 & 0xC0u) != 0x80u) return static_cast<uint32_t>('?');
        return ((first & 0x1Fu) << 6) | (c1 & 0x3Fu);
    }

    // 3-byte sequence
    if ((first & 0xF0u) == 0xE0u) {
        if ((end - cursor) < 2) {
            cursor = end;
            return static_cast<uint32_t>('?');
        }
        const unsigned char c1 = static_cast<unsigned char>(*cursor++);
        const unsigned char c2 = static_cast<unsigned char>(*cursor++);
        if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return static_cast<uint32_t>('?');
        return ((first & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
    }

    // 4-byte sequence
    if ((first & 0xF8u) == 0xF0u) {
        if ((end - cursor) < 3) {
            cursor = end;
            return static_cast<uint32_t>('?');
        }
        const unsigned char c1 = static_cast<unsigned char>(*cursor++);
        const unsigned char c2 = static_cast<unsigned char>(*cursor++);
        const unsigned char c3 = static_cast<unsigned char>(*cursor++);
        if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
            return static_cast<uint32_t>('?');
        }
        return ((first & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) |
               (c3 & 0x3Fu);
    }

    return static_cast<uint32_t>('?');
}

ImWchar ToUiGlyphCodepoint(uint32_t codepoint) {
    // Native UI text rendering supports Latin-1 to cover common Western locales.
    if (codepoint >= 0x0020u && codepoint <= 0x00FFu) {
        return static_cast<ImWchar>(codepoint);
    }
    return static_cast<ImWchar>('?');
}

float SnapToPhysicalPixel(float value, uint32_t framebufferExtent, uint32_t viewportExtent) {
    if (viewportExtent == 0u || framebufferExtent == 0u) {
        return std::round(value);
    }

    const float scale = static_cast<float>(framebufferExtent) /
                        static_cast<float>(viewportExtent);
    if (!(scale > 0.0f)) {
        return std::round(value);
    }

    return std::round(value * scale) / scale;
}

}  // namespace

NativeUiRenderer& NativeUiRenderer::Get() {
    static NativeUiRenderer instance;
    return instance;
}

void NativeUiRenderer::Init(uint32_t width, uint32_t height) {
    if (initialized_) return;

    // At Init time we only receive one size; assume it's the window size (screen points).
    // The framebuffer size will be corrected on the first OnResize from the main loop.
    viewport_width_      = std::max<uint32_t>(1, width);
    viewport_height_     = std::max<uint32_t>(1, height);
    framebuffer_width_   = viewport_width_;
    framebuffer_height_  = viewport_height_;

    CreateResources();
    if (!initialized_) {
        DestroyResources();
    }
}

void NativeUiRenderer::Shutdown() {
    if (!initialized_ && !program_ && !atlas_texture_ && !font_atlas_) {
        return;
    }
    DestroyResources();
}

void NativeUiRenderer::OnResize(uint32_t framebufferWidth, uint32_t framebufferHeight,
                                uint32_t windowWidth, uint32_t windowHeight) {
    framebuffer_width_  = std::max<uint32_t>(1, framebufferWidth);
    framebuffer_height_ = std::max<uint32_t>(1, framebufferHeight);
    viewport_width_     = std::max<uint32_t>(1, windowWidth);
    viewport_height_    = std::max<uint32_t>(1, windowHeight);

    if (!initialized_) return;

    // Screen-space UI geometry must be regenerated for the new viewport.
    InvalidateRetainedGeometry();

}

void NativeUiRenderer::BeginFrame() {
    if (!initialized_) return;

    last_frame_stats_ = FrameStats{};
    frame_quads_submitted_ = 0;
    retain_previous_geometry_ = false;
    frame_reuse_active_ = false;
    frame_sources_dirty_ = false;
    frame_topology_dirty_ = false;
    active_source_id_ = kInvalidRetainedSourceId;
    active_source_recording_ = false;
    frame_source_order_.clear();

    for (auto& [id, source] : retained_sources_) {
        (void)id;
        source.activeThisFrame = false;
    }
}

void NativeUiRenderer::EndFrame() {
    if (!initialized_) return;
    last_frame_stats_.quadsSubmitted = frame_quads_submitted_;

    bool removedSource = false;
    for (auto it = retained_sources_.begin(); it != retained_sources_.end();) {
        if (!it->second.activeThisFrame) {
            it = retained_sources_.erase(it);
            removedSource = true;
        } else {
            ++it;
        }
    }
    if (removedSource) {
        frame_topology_dirty_ = true;
    }

    if (frame_source_order_ != previous_source_order_) {
        frame_topology_dirty_ = true;
    }

    if (retained_geometry_reuse_enabled_ && !frame_sources_dirty_ && !frame_topology_dirty_ &&
        has_geometry_) {
        last_frame_stats_.geometryReused = true;
        return;
    }

    if (frame_source_order_.empty()) {
        if (has_geometry_) {
            vertices_.clear();
            indices_.clear();
            geometry_dirty_ = true;
            UploadGeometry();
            geometry_dirty_ = false;
        }
        previous_source_order_.clear();
        return;
    }

    ComposeFrameGeometryFromSources();
    geometry_dirty_ = true;
    UploadGeometry();
    geometry_dirty_ = false;
    previous_source_order_ = frame_source_order_;
}

bool NativeUiRenderer::BeginRetainedSource(RetainedSourceId sourceId, bool sourceDirty) {
    if (!initialized_ || sourceId == kInvalidRetainedSourceId) {
        return false;
    }

    auto [it, inserted] = retained_sources_.try_emplace(sourceId);
    if (inserted) {
        frame_topology_dirty_ = true;
    }

    SourceGeometry& source = it->second;
    if (!source.activeThisFrame) {
        source.activeThisFrame = true;
        frame_source_order_.push_back(sourceId);
    }

    const bool hasCachedGeometry = !source.indices.empty();
    const bool shouldRecord = sourceDirty || !hasCachedGeometry;
    if (shouldRecord) {
        source.vertices.clear();
        source.indices.clear();
        frame_sources_dirty_ = true;
    }

    active_source_id_ = sourceId;
    active_source_recording_ = shouldRecord;
    return shouldRecord;
}

void NativeUiRenderer::EndRetainedSource() {
    active_source_id_ = kInvalidRetainedSourceId;
    active_source_recording_ = false;
}

void NativeUiRenderer::RetainPreviousFrameGeometry() {
    if (!initialized_) return;
    retain_previous_geometry_ = true;
}

void NativeUiRenderer::InvalidateRetainedGeometry() {
    retain_previous_geometry_ = false;
    frame_reuse_active_ = false;
    frame_sources_dirty_ = true;
    frame_topology_dirty_ = true;
    active_source_id_ = kInvalidRetainedSourceId;
    active_source_recording_ = false;
    retained_sources_.clear();
    frame_source_order_.clear();
    previous_source_order_.clear();
    vertices_.clear();
    indices_.clear();
    geometry_dirty_ = true;
    has_geometry_ = false;
}

void NativeUiRenderer::DrawFilledRect(float x, float y, float width, float height,
                                      const NativeUiColor& color) {
    if (!initialized_ || !active_source_recording_ || width <= 0.0f || height <= 0.0f) return;
    PrepareForDraw();
    const float snappedX0 = SnapToPhysicalPixel(x, framebuffer_width_, viewport_width_);
    const float snappedY0 = SnapToPhysicalPixel(y, framebuffer_height_, viewport_height_);
    const float snappedX1 =
        SnapToPhysicalPixel(x + width, framebuffer_width_, viewport_width_);
    const float snappedY1 =
        SnapToPhysicalPixel(y + height, framebuffer_height_, viewport_height_);
    PushQuad(snappedX0, snappedY0, snappedX1, snappedY1, white_uv_x_, white_uv_y_, white_uv_x_,
             white_uv_y_, color);
}

void NativeUiRenderer::DrawRect(float x, float y, float width, float height, float thickness,
                                const NativeUiColor& color) {
    if (!initialized_ || !active_source_recording_ || width <= 0.0f || height <= 0.0f ||
        thickness <= 0.0f) {
        return;
    }
    geometry_dirty_ = true;
    const float t = std::min(thickness, std::min(width, height) * 0.5f);
    DrawFilledRect(x, y, width, t, color);
    DrawFilledRect(x, y + height - t, width, t, color);
    DrawFilledRect(x, y + t, t, std::max(0.0f, height - 2.0f * t), color);
    DrawFilledRect(x + width - t, y + t, t, std::max(0.0f, height - 2.0f * t), color);
}

void NativeUiRenderer::DrawText(std::string_view text, float x, float y, const NativeUiColor& color,
                                float scale) {
    if (!initialized_ || !active_source_recording_ || !font_ || text.empty() || scale <= 0.0f) {
        return;
    }
    PrepareForDraw();

    ImFontBaked* baked = font_->GetFontBaked(font_base_size_);
    if (!baked) return;

    const float textOriginX = SnapToPhysicalPixel(x, framebuffer_width_, viewport_width_);
    const float textOriginY = SnapToPhysicalPixel(y, framebuffer_height_, viewport_height_);
    float penX     = textOriginX;
    float baseline =
        SnapToPhysicalPixel(textOriginY + baked->Ascent * scale, framebuffer_height_, viewport_height_);
    const char* cursor = text.data();
    const char* end    = text.data() + text.size();

    while (cursor < end) {
        const uint32_t codepoint = DecodeUtf8Codepoint(cursor, end);
        if (codepoint == '\r') continue;
        if (codepoint == '\n') {
            penX = textOriginX;
            baseline =
                SnapToPhysicalPixel(baseline + baked->Size * scale, framebuffer_height_, viewport_height_);
            continue;
        }
        if (codepoint < 32u) continue;

        const ImWchar glyphCode = ToUiGlyphCodepoint(codepoint);
        const ImFontGlyph* glyph = baked->FindGlyph(glyphCode);
        if (!glyph) continue;
        if (!glyph->Visible) {
            penX += glyph->AdvanceX * scale;
            continue;
        }

        const float x0 =
            SnapToPhysicalPixel(penX + glyph->X0 * scale, framebuffer_width_, viewport_width_);
        const float y0 =
            SnapToPhysicalPixel(baseline + glyph->Y0 * scale, framebuffer_height_, viewport_height_);
        const float x1 =
            SnapToPhysicalPixel(penX + glyph->X1 * scale, framebuffer_width_, viewport_width_);
        const float y1 =
            SnapToPhysicalPixel(baseline + glyph->Y1 * scale, framebuffer_height_, viewport_height_);
        PushQuad(x0, y0, x1, y1, glyph->U0, glyph->V0, glyph->U1, glyph->V1, color);

        penX += glyph->AdvanceX * scale;
    }
}

NativeUiRenderer::TextLayoutMetrics NativeUiRenderer::MeasureTextLayout(std::string_view text,
                                                                        float scale) const {
    TextLayoutMetrics metrics{};
    if (!font_ || text.empty() || scale <= 0.0f) return metrics;

    ImFontBaked* baked = font_->GetFontBaked(font_base_size_);
    if (!baked) return metrics;

    metrics.lineHeight = baked->Size * scale;

    float penX     = 0.0f;
    float baseline = baked->Ascent * scale;
    bool hasBounds = false;

    const char* cursor = text.data();
    const char* end    = text.data() + text.size();
    while (cursor < end) {
        const uint32_t codepoint = DecodeUtf8Codepoint(cursor, end);
        if (codepoint == '\r') continue;
        if (codepoint == '\n') break;
        if (codepoint < 32u) continue;

        const ImWchar glyphCode = ToUiGlyphCodepoint(codepoint);
        const ImFontGlyph* glyph = baked->FindGlyph(glyphCode);
        if (!glyph) continue;

        if (glyph->Visible) {
            const float x0 = penX + glyph->X0 * scale;
            const float y0 = baseline + glyph->Y0 * scale;
            const float x1 = penX + glyph->X1 * scale;
            const float y1 = baseline + glyph->Y1 * scale;

            if (!hasBounds) {
                metrics.minX = x0;
                metrics.maxX = x1;
                metrics.minY = y0;
                metrics.maxY = y1;
                hasBounds = true;
            } else {
                metrics.minX = std::min(metrics.minX, x0);
                metrics.minY = std::min(metrics.minY, y0);
                metrics.maxX = std::max(metrics.maxX, x1);
                metrics.maxY = std::max(metrics.maxY, y1);
            }
        }

        penX += glyph->AdvanceX * scale;
    }

    metrics.advanceWidth = penX;
    metrics.hasVisibleInk = hasBounds;

    if (!hasBounds) {
        // Fallback for whitespace-only content: treat line box as visible extents.
        metrics.minX = 0.0f;
        metrics.maxX = metrics.advanceWidth;
        metrics.minY = 0.0f;
        metrics.maxY = metrics.lineHeight;
    }

    return metrics;
}

void NativeUiRenderer::DrawTextAligned(std::string_view text, float x, float y, float width, float height,
                                       const NativeUiColor& color, float scale,
                                       TextHorizontalAlign horizontalAlign,
                                       TextVerticalAlign verticalAlign,
                                       bool useInkBounds) {
    TextPadding defaultPadding{};
    DrawTextAligned(text, x, y, width, height, color, scale, horizontalAlign, verticalAlign,
                    defaultPadding, useInkBounds);
}

void NativeUiRenderer::DrawTextAligned(std::string_view text, float x, float y, float width, float height,
                                       const NativeUiColor& color, float scale,
                                       TextHorizontalAlign horizontalAlign,
                                       TextVerticalAlign verticalAlign,
                                       const TextPadding& padding, bool useInkBounds) {
    if (text.empty() || scale <= 0.0f || width <= 0.0f || height <= 0.0f) return;

    const TextLayoutMetrics metrics = MeasureTextLayout(text, scale);
    if (metrics.lineHeight <= 0.0f && metrics.advanceWidth <= 0.0f) return;

    const float contentX = x + std::max(0.0f, padding.left);
    const float contentY = y + std::max(0.0f, padding.top);
    const float contentW = std::max(0.0f, width - std::max(0.0f, padding.left) -
                                              std::max(0.0f, padding.right));
    const float contentH = std::max(0.0f, height - std::max(0.0f, padding.top) -
                                               std::max(0.0f, padding.bottom));

    const float boxWidth  = useInkBounds ? metrics.InkWidth() : metrics.advanceWidth;
    const float boxHeight = useInkBounds ? metrics.InkHeight() : metrics.lineHeight;
    const float boxOffsetX = useInkBounds ? metrics.minX : 0.0f;
    const float boxOffsetY = useInkBounds ? metrics.minY : 0.0f;

    float originX = contentX - boxOffsetX;
    switch (horizontalAlign) {
        case TextHorizontalAlign::Left:
            originX = contentX - boxOffsetX;
            break;
        case TextHorizontalAlign::Center:
            originX = contentX + (contentW - boxWidth) * 0.5f - boxOffsetX;
            break;
        case TextHorizontalAlign::Right:
            originX = contentX + contentW - boxWidth - boxOffsetX;
            break;
    }

    float originY = contentY - boxOffsetY;
    switch (verticalAlign) {
        case TextVerticalAlign::Top:
            originY = contentY - boxOffsetY;
            break;
        case TextVerticalAlign::Center:
            originY = contentY + (contentH - boxHeight) * 0.5f - boxOffsetY;
            break;
        case TextVerticalAlign::Bottom:
            originY = contentY + contentH - boxHeight - boxOffsetY;
            break;
    }

    DrawText(text, originX, originY, color, scale);
}

float NativeUiRenderer::GetLineHeight(float scale) const {
    if (!font_ || scale <= 0.0f) return 0.0f;
    ImFontBaked* baked = font_->GetFontBaked(font_base_size_);
    return baked ? baked->Size * scale : (font_base_size_ * scale);
}

float NativeUiRenderer::MeasureTextWidth(std::string_view text, float scale) const {
    if (!font_ || text.empty() || scale <= 0.0f) return 0.0f;

    ImFontBaked* baked = font_->GetFontBaked(font_base_size_);
    if (!baked) return 0.0f;

    float width = 0.0f;
    const char* cursor = text.data();
    const char* end    = text.data() + text.size();
    while (cursor < end) {
        const uint32_t codepoint = DecodeUtf8Codepoint(cursor, end);
        if (codepoint == '\n') break;
        if (codepoint < 32u) continue;

        const ImWchar glyphCode = ToUiGlyphCodepoint(codepoint);
        const ImFontGlyph* glyph = baked->FindGlyph(glyphCode);
        if (!glyph) continue;
        width += glyph->AdvanceX * scale;
    }

    return width;
}

void NativeUiRenderer::CreateResources() {

    std::error_code cwdError;
    const auto cwd = std::filesystem::current_path(cwdError);
    if (cwdError) {
        std::cerr << "NativeUiRenderer font pipeline v2 active. cwd='<unavailable>' (error='"
                  << cwdError.message() << "')" << std::endl;
    } else {
        std::cout << "NativeUiRenderer font pipeline v2 active. cwd='" << cwd.string() << "'"
                  << std::endl;
    }

    font_atlas_ = new ImFontAtlas();
    const std::array<std::filesystem::path, 2> fontCandidates = {
        ResolveAsset(kUiFontPath), std::filesystem::path("..") / kUiFontPath};
    for (const auto& candidate : fontCandidates) {
        const std::string fontPath = candidate.string();
        font_ = font_atlas_->AddFontFromFileTTF(fontPath.c_str(), font_base_size_, nullptr,
                                                kUiLatin1GlyphRanges);
        if (font_) {
            std::cout << "NativeUiRenderer loaded UI font '" << fontPath << "'" << std::endl;
            break;
        }
    }

    if (!font_) {
        std::cerr << "NativeUiRenderer using Dear ImGui default font fallback." << std::endl;
        ImFontConfig fallbackConfig;
        fallbackConfig.GlyphRanges = kUiLatin1GlyphRanges;
        font_ = font_atlas_->AddFontDefault(&fallbackConfig);
        if (!font_) {
            font_ = font_atlas_->AddFontDefault();
        }
    }
    if (font_ && font_->LegacySize > 0.0f) {
        font_base_size_ = font_->LegacySize;
    }

    // Build the atlas first so the base layout is established.
    font_atlas_->Build();

    // Warm-up Latin-1 AFTER Build() so on-demand glyph baking
    // adds glyphs into the already-built atlas layout.
    if (font_) {
        if (ImFontBaked* baked = font_->GetFontBaked(font_base_size_)) {
            for (ImWchar cp = 0x0020; cp <= 0x00FF; ++cp) {
                (void)baked->FindGlyph(cp);
            }
            (void)baked->FindGlyph('?');
        }
    }

    // Retrieve final pixel data after warmup may have expanded the atlas.
    unsigned char* atlasPixels = nullptr;
    int atlasWidth             = 0;
    int atlasHeight            = 0;
    font_atlas_->GetTexDataAsAlpha8(&atlasPixels, &atlasWidth, &atlasHeight);

    static const unsigned char kFallbackAtlasPixel = 255u;
    if (!atlasPixels || atlasWidth <= 0 || atlasHeight <= 0) {
        std::cerr
            << "NativeUiRenderer failed to build font atlas; using 1x1 white fallback atlas."
            << std::endl;
        atlasPixels = const_cast<unsigned char*>(&kFallbackAtlasPixel);
        atlasWidth  = 1;
        atlasHeight = 1;
        white_uv_x_ = 0.5f;
        white_uv_y_ = 0.5f;
    } else {
        white_uv_x_ = font_atlas_->TexUvWhitePixel.x;
        white_uv_y_ = font_atlas_->TexUvWhitePixel.y;
    }

    if (!font_) {
        std::cerr << "NativeUiRenderer text rendering disabled (font unavailable)." << std::endl;
    }

    const size_t atlasPixelsCount =
        static_cast<size_t>(atlasWidth) * static_cast<size_t>(atlasHeight);
    std::vector<uint8_t> coverage(atlasPixels, atlasPixels + atlasPixelsCount);

    const int whiteX = std::clamp(static_cast<int>(white_uv_x_ * static_cast<float>(atlasWidth)),
                                  0, atlasWidth - 1);
    const int whiteY = std::clamp(static_cast<int>(white_uv_y_ * static_cast<float>(atlasHeight)),
                                  0, atlasHeight - 1);
    coverage[static_cast<size_t>(whiteY) * static_cast<size_t>(atlasWidth) +
             static_cast<size_t>(whiteX)] = 255;

    GLint previousTexture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
    GLint previousAlign = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousAlign);
    glGenTextures(1, &atlas_texture_);
    glBindTexture(GL_TEXTURE_2D, atlas_texture_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, atlasWidth, atlasHeight, 0, GL_RED, GL_UNSIGNED_BYTE,
                 coverage.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, previousAlign);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTexture));

    const GLuint vs = CompileUiShader(GL_VERTEX_SHADER, kUiVertexSource);
    const GLuint fs = CompileUiShader(GL_FRAGMENT_SHADER, kUiFragmentSource);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return;
    }
    program_ = glCreateProgram();
    glAttachShader(program_, vs);
    glAttachShader(program_, fs);
    glLinkProgram(program_);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = GL_FALSE;
    glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(program_, sizeof(log), nullptr, log);
        SE_LOG_ERROR("NativeUiRenderer shader link failed: {}", log);
        return;
    }
    projection_loc_ = glGetUniformLocation(program_, "u_Projection");
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_Atlas"), 0);
    glUseProgram(0);

    RecreateGeometryBuffers(4096, 6144);

    initialized_    = true;
    geometry_dirty_ = true;
    has_geometry_   = false;
    SE_LOG_INFO("NativeUiRenderer initialized (OpenGL overlay).");
}

void NativeUiRenderer::DestroyResources() {
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vertex_buffer_) glDeleteBuffers(1, &vertex_buffer_);
    if (index_buffer_) glDeleteBuffers(1, &index_buffer_);
    if (atlas_texture_) glDeleteTextures(1, &atlas_texture_);
    if (program_) glDeleteProgram(program_);
    vao_ = vertex_buffer_ = index_buffer_ = atlas_texture_ = program_ = 0;
    projection_loc_ = -1;

    delete font_atlas_;
    font_atlas_ = nullptr;
    font_       = nullptr;

    vertices_.clear();
    indices_.clear();
    retained_sources_.clear();
    frame_source_order_.clear();
    previous_source_order_.clear();
    vertex_capacity_ = 0;
    index_capacity_  = 0;
    initialized_     = false;
    retain_previous_geometry_ = false;
    frame_reuse_active_       = false;
    frame_sources_dirty_      = false;
    frame_topology_dirty_     = false;
    active_source_id_         = kInvalidRetainedSourceId;
    active_source_recording_  = false;
    geometry_dirty_           = true;
    has_geometry_             = false;
    frame_quads_submitted_    = 0;
    last_frame_stats_         = FrameStats{};

    SE_LOG_INFO("NativeUiRenderer shut down.");
}

void NativeUiRenderer::RecreateGeometryBuffers(size_t requiredVertexCount, size_t requiredIndexCount) {
    vertex_capacity_ = NextPow2(std::max<size_t>(requiredVertexCount, 6));
    index_capacity_  = NextPow2(std::max<size_t>(requiredIndexCount, 6));

    GLint previousVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
    if (!vao_) glGenVertexArrays(1, &vao_);
    if (!vertex_buffer_) glGenBuffers(1, &vertex_buffer_);
    if (!index_buffer_) glGenBuffers(1, &index_buffer_);

    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertex_capacity_ * sizeof(UiVertex)),
                 nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<const void*>(offsetof(UiVertex, position)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<const void*>(offsetof(UiVertex, uv)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(UiVertex),
                          reinterpret_cast<const void*>(offsetof(UiVertex, color)));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(index_capacity_ * sizeof(uint32_t)),
                 nullptr, GL_DYNAMIC_DRAW);
    glBindVertexArray(static_cast<GLuint>(previousVao));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void NativeUiRenderer::UploadGeometry() {
    if (!vao_) return;

    last_frame_stats_.drawCallsIssued  = 0;
    last_frame_stats_.verticesUploaded = 0;
    last_frame_stats_.indicesUploaded  = 0;
    last_frame_stats_.geometryUploaded = false;

    if (vertices_.size() > vertex_capacity_ || indices_.size() > index_capacity_) {
        RecreateGeometryBuffers(vertices_.size(), indices_.size());
    }

    GLint previousVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
    glBindVertexArray(vao_);
    if (!vertices_.empty()) {
        glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer_);
        glBufferSubData(GL_ARRAY_BUFFER, 0,
                        static_cast<GLsizeiptr>(vertices_.size() * sizeof(UiVertex)), vertices_.data());
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        last_frame_stats_.verticesUploaded = static_cast<uint32_t>(vertices_.size());
        last_frame_stats_.geometryUploaded = true;
    }
    if (!indices_.empty()) {
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0,
                        static_cast<GLsizeiptr>(indices_.size() * sizeof(uint32_t)), indices_.data());
        last_frame_stats_.indicesUploaded  = static_cast<uint32_t>(indices_.size());
        last_frame_stats_.geometryUploaded = true;
    }
    glBindVertexArray(static_cast<GLuint>(previousVao));

    has_geometry_ = !indices_.empty();
    if (!indices_.empty()) {
        last_frame_stats_.drawCallsIssued = 1;
    }
}

void NativeUiRenderer::UpdateCameraProjection() {
    // Render() builds the orthographic projection from the current viewport size.
}

void NativeUiRenderer::Render() {
    if (!initialized_ || !has_geometry_ || indices_.empty() || !program_) return;

    GLint previousProgram = 0, previousVao = 0, previousTexture = 0, previousActive = 0;
    GLint previousViewport[4] = {};
    glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActive);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    const GLboolean blend   = glIsEnabled(GL_BLEND);
    const GLboolean depth   = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cull    = glIsEnabled(GL_CULL_FACE);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint srcRgb = 0, dstRgb = 0, srcA = 0, dstA = 0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstA);

    glViewport(0, 0, static_cast<GLsizei>(framebuffer_width_), static_cast<GLsizei>(framebuffer_height_));
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);

    // Screen points, origin top-left, y down (matches mouse coordinates).
    const float w = static_cast<float>(viewport_width_);
    const float h = static_cast<float>(viewport_height_);
    const float projection[16] = {2.0f / w, 0.0f,      0.0f,  0.0f,
                                  0.0f,     -2.0f / h, 0.0f,  0.0f,
                                  0.0f,     0.0f,      -1.0f, 0.0f,
                                  -1.0f,    1.0f,      0.0f,  1.0f};
    glUseProgram(program_);
    glUniformMatrix4fv(projection_loc_, 1, GL_FALSE, projection);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
    glBindTexture(GL_TEXTURE_2D, atlas_texture_);
    glBindVertexArray(vao_);
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(indices_.size()), GL_UNSIGNED_INT, nullptr);

    glBindVertexArray(static_cast<GLuint>(previousVao));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTexture));
    glActiveTexture(static_cast<GLenum>(previousActive));
    glUseProgram(static_cast<GLuint>(previousProgram));
    glBlendFuncSeparate(srcRgb, dstRgb, srcA, dstA);
    if (!blend) glDisable(GL_BLEND);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (cull) glEnable(GL_CULL_FACE);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
}

void NativeUiRenderer::ComposeFrameGeometryFromSources() {
    vertices_.clear();
    indices_.clear();

    for (RetainedSourceId sourceId : frame_source_order_) {
        auto it = retained_sources_.find(sourceId);
        if (it == retained_sources_.end()) continue;

        const SourceGeometry& source = it->second;
        if (source.vertices.empty() || source.indices.empty()) continue;

        const uint32_t base = static_cast<uint32_t>(vertices_.size());
        vertices_.insert(vertices_.end(), source.vertices.begin(), source.vertices.end());
        indices_.reserve(indices_.size() + source.indices.size());
        for (uint32_t index : source.indices) {
            indices_.push_back(base + index);
        }
    }
}

NativeUiRenderer::SourceGeometry* NativeUiRenderer::GetWritableSource() {
    if (!active_source_recording_ || active_source_id_ == kInvalidRetainedSourceId) {
        return nullptr;
    }

    auto it = retained_sources_.find(active_source_id_);
    if (it == retained_sources_.end()) {
        return nullptr;
    }

    return &it->second;
}

void NativeUiRenderer::PrepareForDraw() {
    geometry_dirty_ = true;
}

void NativeUiRenderer::PushQuad(float x0, float y0, float x1, float y1, float u0, float v0,
                                float u1, float v1, const NativeUiColor& color) {
    SourceGeometry* source = GetWritableSource();
    if (!source) return;
    if (x1 <= x0 || y1 <= y0) return;
    if (source->vertices.size() + 4 > static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
        return;
    }

    const uint8_t cr = ToByte(color.r);
    const uint8_t cg = ToByte(color.g);
    const uint8_t cb = ToByte(color.b);
    const uint8_t ca = ToByte(color.a);

    const uint32_t base = static_cast<uint32_t>(source->vertices.size());
    const float finalV0 = flip_uv_v_ ? (1.0f - v0) : v0;
    const float finalV1 = flip_uv_v_ ? (1.0f - v1) : v1;

    UiVertex v0s;
    v0s.position[0] = x0;
    v0s.position[1] = y0;
    v0s.position[2] = 0.0f;
    v0s.uv[0]       = u0;
    v0s.uv[1]       = finalV0;
    v0s.color[0]    = cr;
    v0s.color[1]    = cg;
    v0s.color[2]    = cb;
    v0s.color[3]    = ca;

    UiVertex v1s = v0s;
    v1s.position[0] = x1;
    v1s.uv[0]       = u1;

    UiVertex v2s = v0s;
    v2s.position[0] = x1;
    v2s.position[1] = y1;
    v2s.uv[0]       = u1;
    v2s.uv[1]       = finalV1;

    UiVertex v3s = v0s;
    v3s.position[1] = y1;
    v3s.uv[1]       = finalV1;

    source->vertices.push_back(v0s);
    source->vertices.push_back(v1s);
    source->vertices.push_back(v2s);
    source->vertices.push_back(v3s);

    source->indices.push_back(base + 0);
    source->indices.push_back(base + 1);
    source->indices.push_back(base + 2);
    source->indices.push_back(base + 0);
    source->indices.push_back(base + 2);
    source->indices.push_back(base + 3);
    frame_quads_submitted_++;
}

uint8_t NativeUiRenderer::ToByte(float value) {
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

}  // namespace se::ui
