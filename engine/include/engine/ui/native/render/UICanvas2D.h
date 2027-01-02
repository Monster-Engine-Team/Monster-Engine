#pragma once

#include <se_pch.h>
#include <cstdint>
#include <vector>
#include <memory>
#include <functional>
#include <string>
#include <unordered_map>

#include "engine/ui/native/render/UIBackdrop.h"
#include "engine/ui/native/render/UIRetainedMesh.h"

namespace se::ui {

// Draw command types
enum class DrawCommandType : uint8_t {
    RECT,
    RECT_FILLED,
    TEXTURE,
    TEXTURE_RECT,
    NINE_PATCH,
    TEXT,
    LINE,
    CIRCLE,
    BOX,
    SHADOW,
    POLYGON,
    SCISSOR_PUSH,
    SCISSOR_POP
};

// Draw command data structures
struct DrawRect {
    glm::vec4 rect;  // x, y, width, height
    glm::vec4 color;
    float lineWidth = 1.0f;
};

struct DrawRectFilled {
    glm::vec4 rect;
    glm::vec4 color;
    float cornerRadius = 0.0f;
};

struct DrawTexture {
    uint32_t textureId;
    glm::vec4 rect;
    glm::vec4 uvRect;  // u0, v0, u1, v1
    glm::vec4 modulate;
};

struct DrawNinePatch {
    uint32_t textureId;
    glm::vec4 rect;
    glm::vec4 sourceRect;
    glm::vec4 margins;  // left, top, right, bottom
    glm::vec4 modulate;
};

struct DrawText {
    std::string text;
    glm::vec2 position;
    glm::vec4 color;
    uint32_t fontId;
    float fontSize;
};

struct DrawLine {
    glm::vec2 from;
    glm::vec2 to;
    glm::vec4 color;
    float width;
};

struct DrawCircle {
    glm::vec2 center;
    float radius;
    glm::vec4 color;
    bool filled;
};

// A rectangle with what a user interface puts on one: round corners, an outline, a picture.
struct DrawBox {
    glm::vec4 rect;  // in the current transform's units
    glm::vec4 color;
    float radius = 0.0f;
    float line = 0.0f;        // above 0: only an outline this wide, inside the edge
    uint32_t textureId = 0;   // multiplied by the color
    glm::vec4 uvRect{0, 0, 1, 1};
    glm::vec4 part{0, 0, 1, 1};  // the part of the rectangle that is drawn: x0, y0, x1, y1
    bool hard = false;           // no soft edge: for pieces that touch

    // A gradient: the color turns into `endColor`. For a point of the rectangle, from (0, 0) to
    // (1, 1), blendAt + x * blendX + y * blendY goes from 0 to 1 long, or only its x from 0 to 1.
    enum class Blend { None, Along, Around } blend = Blend::None;
    glm::vec4 endColor{1.0f};
    glm::vec2 blendAt{0.0f}, blendX{0.0f}, blendY{0.0f};

    // Only this much of a turn round the middle, in degrees clockwise from the top.
    float arcFrom = 0.0f, arcSweep = 360.0f;
    bool roundEnds = false;  // of an outline with the shape of a ring
    glm::vec4 sides{1.0f};   // of an outline: how much of `line` the left, top, right and bottom one have

    // Above 0, what is behind it with a blur of this sigma, in pixels of the screen; of its color
    // only the opacity counts. Needs a mesh: Render skips it.
    float behind = 0.0f;
};

// The soft shadow of a rectangle with round corners, or a glow.
struct DrawShadow {
    glm::vec4 rect;  // what casts it
    glm::vec4 color;
    float radius = 0.0f;
    glm::vec2 offset{0.0f};
    float blur = 0.0f;    // how far the edge is spread, in and out of it: as in CSS, twice the sigma
    float spread = 0.0f;  // larger than what casts it by this much on each side
    bool under = true;    // also drawn under what casts it, which may be seen through
};

// What is done to the letters of a text, in pixels of the font.
struct UITextLook {
    float spacing = 0.0f;  // more room after each letter
    float outline = 0.0f;  // the letters are this much fatter
    float blur = 0.0f;
};

struct DrawScissor {
    glm::vec4 rect;
};

// Unified draw command
struct DrawCommand {
    DrawCommandType type;
    int32_t zIndex = 0;
    glm::mat3 transform{1.0f};
    
    union {
        DrawRect rect;
        DrawRectFilled rectFilled;
        DrawTexture texture;
        DrawNinePatch ninePatch;
        DrawLine line;
        DrawCircle circle;
        DrawBox box;
        DrawShadow shadow;
        DrawScissor scissor;
    };
    
    // Text needs separate storage due to std::string
    std::string textContent;
    glm::vec2 textPosition;
    glm::vec4 textColor;
    uint32_t textFontId;
    float textFontSize;
    float textUnit = 0.0f;  // 0: placed in pixels, whatever the transform
    UITextLook textLook;
    
    DrawCommand() : type(DrawCommandType::RECT), rectFilled{} {}
    ~DrawCommand() = default;
};

/**
 * @class UICanvas2D
 * @brief Retained-mode 2D rendering system for UI
 *
 * Collects draw commands from UI controls and renders them
 * in order using OpenGL batch rendering.
 */
class UICanvas2D {
public:
    static UICanvas2D& Get();

    // A canvas of one's own: its commands are apart from those of Get().
    UICanvas2D();
    ~UICanvas2D();
    // Frees what it has on the graphics card, while there is still a context to do it in.
    void Shutdown() { ShutdownResources(); }

    // Frame management
    void BeginFrame();
    void EndFrame();
    void Render();

    // For who keeps what it draws (UIRetainedMesh): the commands since BeginFrame, or the last Take, as rectangles. They are
    // not drawn by Render, and their z order is not used. `cuts` cut all of them.
    void Take(UIGeometry& taken, const UICutsPtr& cuts = nullptr);
    void Draw(UIRetainedMesh& mesh);

    // Overlay management - overlays are rendered on top and not cleared by BeginFrame
    void BeginOverlay();
    void EndOverlay();
    void ClearOverlays();
    
    // Retained mode control
    void MarkDirty() { isDirty_ = true; }
    bool IsDirty() const { return isDirty_; }
    bool HasCachedCommands() const { return !cachedCommands_.empty(); }
    
    // Transform stack
    void PushTransform(const glm::mat3& transform);
    void PopTransform();
    glm::mat3 GetCurrentTransform() const;
    
    // Drawing commands
    void DrawRect(const glm::vec4& rect, const glm::vec4& color, float lineWidth = 1.0f);
    void DrawRectFilled(const glm::vec4& rect, const glm::vec4& color, float cornerRadius = 0.0f);
    void DrawTexture(uint32_t textureId, const glm::vec4& rect, const glm::vec4& uvRect = {0, 0, 1, 1}, const glm::vec4& modulate = {1, 1, 1, 1});
    void DrawNinePatch(uint32_t textureId, const glm::vec4& rect, const glm::vec4& sourceRect, const glm::vec4& margins, const glm::vec4& modulate = {1, 1, 1, 1});
    void DrawText(const std::string& text, const glm::vec2& position, const glm::vec4& color, uint32_t fontId = 0, float fontSize = 16.0f);
    void DrawLine(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color, float width = 1.0f);
    void DrawCircle(const glm::vec2& center, float radius, const glm::vec4& color, bool filled = true);
    // These two follow PushTransform, turns and scales included.
    void DrawBox(const struct DrawBox& box);
    void DrawShadow(const struct DrawShadow& shadow);
    // `pixels` is the size the letters are made at; `unit` is how long one of those pixels is in the
    // current transform.
    void DrawTextIn(const std::string& text, const glm::vec2& position, const glm::vec4& color, uint32_t fontId, float pixels, float unit,
                    const UITextLook& look = {});

    // An image file as a texture for DrawTexture (RGBA, mipmapped), loaded once per path. Returns 0
    // when the file cannot be read; `size` gets its pixel size.
    uint32_t LoadTexture(const std::string& path, glm::ivec2* size = nullptr);

    // Reads the image files again when they are next asked for.
    void ForgetTextures();

    // An image file as RGBA bytes, top row first, whatever stb's shared flip switch holds. Empty
    // when the file cannot be read.
    static std::vector<uint8_t> ReadImage(const std::string& path, glm::ivec2& size);
    
    // Scissor (clipping)
    void PushScissor(const glm::vec4& rect);
    void PopScissor();
    
    // Z-ordering
    void SetZIndex(int32_t z) { currentZIndex_ = z; }
    int32_t GetZIndex() const { return currentZIndex_; }
    
    // Viewport
    void SetViewport(float width, float height);
    glm::vec2 GetViewportSize() const { return viewportSize_; }
    
private:
    void InitializeResources();
    void ShutdownResources();
    void FlushBatch();
    void RenderCommands(const std::vector<DrawCommand>& commands);
    void BeginDrawing();
    void EndDrawing();
    
    // Sorted rendering
    void SortCommands();
    
private:
    std::vector<DrawCommand> commands_;
    std::vector<DrawCommand> cachedCommands_;  // Persisted commands for retained mode
    std::vector<DrawCommand> overlayCommands_;  // Overlay commands - never cleared by BeginFrame
    std::vector<DrawCommand> cachedOverlayCommands_;  // Cached overlays for rendering
    std::vector<glm::mat3> transformStack_;
    std::vector<glm::vec4> scissorStack_;
    
    int32_t currentZIndex_ = 0;
    glm::vec2 viewportSize_{1920.0f, 1080.0f};
    bool isDirty_ = true;  // True if commands need to be re-rendered
    bool isInOverlayMode_ = false;  // True when collecting overlay commands
    
    // OpenGL resources
    // One batch: drawn when the texture it needs changes, at a scissor change and at the end.
    void PushQuad(const glm::vec2 (&corners)[4], const glm::vec2 (&uvs)[4], const glm::vec4& color, const glm::vec4& shape,
                  const float* tilts = nullptr);
    void PushBox(const struct DrawBox& box, const glm::mat3& transform);
    void PushShadow(const struct DrawShadow& shadow, const glm::mat3& transform);
    void AddQuad(const UIVertex (&corners)[4]);
    void UseTexture(uint32_t textureId);
    std::vector<UIVertex> batchVertices_;
    std::vector<uint32_t> batchIndices_;
    uint32_t batchTexture_ = 0;
    UIGeometry* taken_ = nullptr;  // during Take: where the rectangles go, and the scissor they have
    glm::ivec4 takenScissor_{0};
    UICutsPtr takenCuts_;
    size_t vertexCapacity_ = 0;
    size_t indexCapacity_ = 0;
    struct LoadedTexture {
        uint32_t id = 0;
        glm::ivec2 size{0};
    };
    std::unordered_map<std::string, LoadedTexture> textureCache_;

    uint32_t vao_ = 0;
    uint32_t vbo_ = 0;
    uint32_t ebo_ = 0;
    uint32_t shaderProgram_ = 0;
    UIBackdrop backdrop_;
    
    bool initialized_ = false;
};

}  // namespace se::ui
