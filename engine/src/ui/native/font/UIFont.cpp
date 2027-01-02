#include "engine/ui/native/font/UIFont.h"
#include "engine/ui/native/font/UIFontManager.h"
#include "engine/Log.h"
#include "engine/core/Project.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_STROKER_H

#include <glad/glad.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace se::ui {

uint32_t NextCodepoint(const std::string& text, size_t& at) {
    const auto     byte  = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
    const uint32_t first = byte(at++);
    const int      more  = first >= 0xF0 && first < 0xF8 ? 3 : first >= 0xE0 ? 2 : first >= 0xC2 ? 1 : 0;
    if (first < 0x80 || first >= 0xF8 || more == 0 || at + more > text.size()) return first;
    uint32_t code = first & (0x3Fu >> more);
    for (int i = 0; i < more; ++i) {
        if ((byte(at + i) & 0xC0) != 0x80) return first;
        code = code << 6 | (byte(at + i) & 0x3Fu);
    }
    at += more;
    return code;
}

namespace {

// A letter's coverage, one byte a pixel with no gaps.
struct Shape {
    std::vector<unsigned char> pixels;
    int width = 0, height = 0, left = 0, top = 0;

    void Read(const FT_Bitmap& bitmap, int fromLeft, int fromTop) {
        width = static_cast<int>(bitmap.width), height = static_cast<int>(bitmap.rows);
        left = fromLeft, top = fromTop;
        pixels.resize(size_t(width) * size_t(height));
        for (int y = 0; y < height; ++y) std::copy_n(bitmap.buffer + std::ptrdiff_t(y) * bitmap.pitch, width, pixels.data() + size_t(y) * size_t(width));
    }

    void Blur(float sigma) {
        if (pixels.empty()) return;
        const int reach = std::max(1, static_cast<int>(std::ceil(3.0f * sigma)));
        std::vector<float> weight(size_t(reach) + 1);
        float total = 0.0f;
        for (int i = 0; i <= reach; ++i) {
            weight[size_t(i)] = std::exp(-0.5f * float(i * i) / (sigma * sigma));
            total += weight[size_t(i)] * (i ? 2.0f : 1.0f);
        }
        const int wide = width + 2 * reach, high = height + 2 * reach;
        std::vector<float> rows(size_t(wide) * size_t(height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < wide; ++x) {
                float sum = 0.0f;
                for (int k = std::max(-reach, reach - x); k <= std::min(reach, width - 1 + reach - x); ++k)
                    sum += weight[size_t(std::abs(k))] * pixels[size_t(y) * size_t(width) + size_t(x - reach + k)];
                rows[size_t(y) * size_t(wide) + size_t(x)] = sum / total;
            }
        pixels.assign(size_t(wide) * size_t(high), 0);
        for (int y = 0; y < high; ++y)
            for (int x = 0; x < wide; ++x) {
                float sum = 0.0f;
                for (int k = std::max(-reach, reach - y); k <= std::min(reach, height - 1 + reach - y); ++k)
                    sum += weight[size_t(std::abs(k))] * rows[size_t(y - reach + k) * size_t(wide) + size_t(x)];
                pixels[size_t(y) * size_t(wide) + size_t(x)] = static_cast<unsigned char>(std::min(sum / total + 0.5f, 255.0f));
            }
        width = wide, height = high, left -= reach, top += reach;
    }
};

// The letter that is loaded, fatter by `outline` pixels on every side.
bool Fatten(FT_Library library, FT_GlyphSlot slot, float outline, Shape& shape) {
    FT_Glyph glyph = nullptr;
    FT_Stroker stroker = nullptr;
    bool made = false;
    if (slot->format == FT_GLYPH_FORMAT_OUTLINE && !FT_Get_Glyph(slot, &glyph) && !FT_Stroker_New(library, &stroker)) {
        FT_Stroker_Set(stroker, static_cast<FT_Fixed>(outline * 64.0f), FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
        if (!FT_Glyph_StrokeBorder(&glyph, stroker, 0, 1) && !FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, nullptr, 1)) {
            const auto bitmap = reinterpret_cast<FT_BitmapGlyph>(glyph);
            shape.Read(bitmap->bitmap, bitmap->left, bitmap->top);
            made = true;
        }
    }
    if (stroker) FT_Stroker_Done(stroker);
    if (glyph) FT_Done_Glyph(glyph);
    return made;
}

}  // namespace

UIFont::UIFont(const std::string& path, float fontSize, float outline, float blur)
    : fontPath_(path), fontSize_(fontSize), outline_(outline), blur_(blur) {
    // Room for the letters of a western language at this size.
    const float room = fontSize + 2.0f * outline + 3.0f * blur;
    if (room > 32.0f) atlasWidth_ = atlasHeight_ = room > 72.0f ? 2048 : 1024;
}

UIFont::~UIFont() {
    Unload();
}

bool UIFont::Load() {
    if (loaded_) return true;
    
    auto& manager = UIFontManager::Get();
    FT_Library ftLib = manager.GetFTLibrary();
    
    if (!ftLib) {
        SE_LOG_ERROR("[UIFont] FreeType not initialized");
        return false;
    }
    
    FT_Error error = FT_New_Face(ftLib, ResolveAsset(fontPath_).string().c_str(), 0, &ftFace_);
    if (error == FT_Err_Unknown_File_Format) {
        SE_LOG_ERROR("[UIFont] Unsupported font format: {}", fontPath_);
        return false;
    } else if (error) {
        SE_LOG_ERROR("[UIFont] Failed to load font file: {} (error {})", fontPath_, error);
        return false;
    }
    
    // Set pixel size
    error = FT_Set_Pixel_Sizes(ftFace_, 0, static_cast<FT_UInt>(fontSize_));
    if (error) {
        SE_LOG_ERROR("[UIFont] Failed to set font size: {}", fontSize_);
        FT_Done_Face(ftFace_);
        ftFace_ = nullptr;
        return false;
    }
    
    // Get metrics
    lineHeight_ = static_cast<float>(ftFace_->size->metrics.height >> 6);
    ascender_ = static_cast<float>(ftFace_->size->metrics.ascender >> 6);
    descender_ = static_cast<float>(ftFace_->size->metrics.descender >> 6);
    
    // Create texture atlas
    CreateAtlasTexture();
    
    // Pre-load ASCII characters (32-126); big letters are made when they are used.
    for (uint32_t c = 32; c < 127 && fontSize_ <= 72.0f && outline_ <= 0.0f && blur_ <= 0.0f; ++c) {
        GetGlyph(c);
    }
    
    loaded_ = true;
    SE_LOG_DEBUG("[UIFont] Loaded: {} at {}px (line height: {})", fontPath_, fontSize_, lineHeight_);
    
    return true;
}

void UIFont::Unload() {
    if (atlasTextureId_) {
        glDeleteTextures(1, &atlasTextureId_);
        atlasTextureId_ = 0;
    }
    
    if (ftFace_) {
        FT_Done_Face(ftFace_);
        ftFace_ = nullptr;
    }
    
    glyphCache_.clear();
    loaded_ = false;
}

void UIFont::CreateAtlasTexture() {
    glGenTextures(1, &atlasTextureId_);
    glBindTexture(GL_TEXTURE_2D, atlasTextureId_);
    
    // For single-channel texture
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    
    // Create texture and clear to zeros (black)
    std::vector<unsigned char> clearData(atlasWidth_ * atlasHeight_, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, atlasWidth_, atlasHeight_, 0, GL_RED, GL_UNSIGNED_BYTE, clearData.data());
    
    // Set parameters for clean text rendering
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    glBindTexture(GL_TEXTURE_2D, 0);
    
    // Start cursor with margin
    atlasCursorX_ = 1;
    atlasCursorY_ = 1;
    
    SE_LOG_DEBUG("[UIFont] Created atlas texture {}x{}", atlasWidth_, atlasHeight_);
}

const UIGlyph& UIFont::GetGlyph(uint32_t codepoint) {
    // Check cache
    auto it = glyphCache_.find(codepoint);
    if (it != glyphCache_.end()) {
        return it->second;
    }
    
    // Rasterize and cache
    UIGlyph glyph;
    if (RasterizeGlyph(codepoint, glyph)) {
        glyphCache_[codepoint] = glyph;
        return glyphCache_[codepoint];
    }
    
    glyphCache_[codepoint] = invalidGlyph_;  // (not tried again every frame)
    return invalidGlyph_;
}

bool UIFont::RasterizeGlyph(uint32_t codepoint, UIGlyph& outGlyph) {
    if (!ftFace_) return false;
    
    FT_UInt glyphIndex = FT_Get_Char_Index(ftFace_, codepoint);
    
    const bool fat   = outline_ > 0.0f;
    FT_Error   error = FT_Load_Glyph(ftFace_, glyphIndex, fat ? FT_LOAD_NO_BITMAP : FT_LOAD_RENDER);
    if (error) {
        SE_LOG_WARN("[UIFont] Failed to load glyph for codepoint {}", codepoint);
        return false;
    }
    
    FT_GlyphSlot slot = ftFace_->glyph;
    Shape shape;
    if (fat && !Fatten(UIFontManager::Get().GetFTLibrary(), slot, outline_, shape)) return false;
    if (!fat) shape.Read(slot->bitmap, slot->bitmap_left, slot->bitmap_top);
    if (blur_ > 0.0f) shape.Blur(blur_ * 0.5f);
    
    outGlyph.width = shape.width;
    outGlyph.height = shape.height;
    outGlyph.bearingX = shape.left;
    outGlyph.bearingY = shape.top;
    outGlyph.advance = static_cast<int>(slot->advance.x >> 6);
    outGlyph.exactAdvance = static_cast<float>(slot->linearHoriAdvance) / 65536.0f;
    
    // Check if glyph fits in current row (2px padding to prevent texture bleeding)
    if (atlasCursorX_ + outGlyph.width + 2 >= atlasWidth_) {
        // Move to next row
        atlasCursorX_ = 1;  // Start with 1px margin from edge
        atlasCursorY_ += atlasRowHeight_ + 2;
        atlasRowHeight_ = 0;
    }
    
    // Check if we need to expand atlas
    if (atlasCursorY_ + outGlyph.height + 2 >= atlasHeight_) {
        SE_LOG_WARN("[UIFont] Atlas full, glyph {} not added", codepoint);
        return false;
    }
    
    // Upload to atlas
    outGlyph.atlasX = atlasCursorX_;
    outGlyph.atlasY = atlasCursorY_;
    
    if (outGlyph.width > 0 && outGlyph.height > 0) {
        UploadGlyphToAtlas(outGlyph, shape.pixels.data());
    }
    
    // Calculate UV coordinates
    outGlyph.u0 = static_cast<float>(outGlyph.atlasX) / atlasWidth_;
    outGlyph.v0 = static_cast<float>(outGlyph.atlasY) / atlasHeight_;
    outGlyph.u1 = static_cast<float>(outGlyph.atlasX + outGlyph.width) / atlasWidth_;
    outGlyph.v1 = static_cast<float>(outGlyph.atlasY + outGlyph.height) / atlasHeight_;
    
    outGlyph.valid = true;
    
    // Update cursor (2px padding)
    atlasCursorX_ += outGlyph.width + 2;
    atlasRowHeight_ = std::max(atlasRowHeight_, outGlyph.height);
    
    return true;
}

void UIFont::UploadGlyphToAtlas(const UIGlyph& glyph, const unsigned char* bitmap) {
    glBindTexture(GL_TEXTURE_2D, atlasTextureId_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    
    glTexSubImage2D(
        GL_TEXTURE_2D, 0,
        glyph.atlasX, glyph.atlasY,
        glyph.width, glyph.height,
        GL_RED, GL_UNSIGNED_BYTE,
        bitmap
    );
    
    glBindTexture(GL_TEXTURE_2D, 0);
}

float UIFont::MeasureWidth(const std::string& text) {
    float width = 0.0f;
    for (size_t i = 0; i < text.size();) width += GetGlyph(NextCodepoint(text, i)).exactAdvance;
    return width;
}

glm::vec2 UIFont::MeasureText(const std::string& text) {
    float width = 0.0f;
    float height = lineHeight_;
    
    for (size_t i = 0; i < text.size();) {
        // Use GetGlyph to ensure glyphs are loaded on demand
        const UIGlyph& glyph = GetGlyph(NextCodepoint(text, i));
        width += glyph.advance;
    }
    
    return {width, height};
}

}  // namespace se::ui
