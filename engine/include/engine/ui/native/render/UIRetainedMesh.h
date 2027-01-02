#pragma once

#include <array>
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se::ui {

struct UIVertex {
    glm::vec2 position;
    glm::vec2 uv;  // texture coordinates; for a rounded shape, the pixel offset from its centre
    glm::vec4 color;
    glm::vec4 shape;  // half width, half height, corner radius, mode (0 flat, 1 texture, 2 glyph, 3
                      // rounded, 4 hard)
    glm::vec4 box{0.0f};  // rounded: texture coordinates, outline width, 1 with a texture

    static void Describe();  // to the vertex array in use, for the buffer in use
};

// The edges that cut what is in a box with round corners, or in a turned one: a scissor only cuts
// along upright rectangles. One box in another is cut by both, up to kMost of them.
struct UICuts {
    static constexpr int kMost = 4;

    // From a pixel to the offset from the box's centre, along its width and its height. The last
    // number of each is half of that length. All in pixels.
    std::array<glm::vec4, kMost * 2> rows{};
    std::array<glm::vec4, kMost>     corners{};  // the radius, and three that are not used
    int                              count = 0;

    bool operator==(const UICuts&) const = default;
    bool Contains(const glm::vec2& pixel) const;
};
using UICutsPtr = std::shared_ptr<const UICuts>;  // null: none

// Rectangles ready to draw: four vertices for each, and what has to be bound for it.
struct UIGeometry {
    static constexpr uint32_t kAnyTexture = 0,
                              kNothing    = UINT32_MAX;  // (nothing: room that is not used)

    std::vector<UIVertex> vertices;
    std::vector<uint32_t> textures;
    std::vector<glm::ivec4>
        scissors;  // pixels from the top left: x, y, width, height; a negative width for none
    std::vector<UICutsPtr> cuts;

    uint32_t Quads() const {
        return static_cast<uint32_t>(textures.size());
    }
    void Clear() {
        vertices.clear(), textures.clear(), scissors.clear(), cuts.clear();
    }
    void Resize(uint32_t quads);
};

/**
 * @class UIRetainedMesh
 * @brief The rectangles of an interface, kept on the graphics card between frames
 *
 * Who draws the interface splits it in parts, and stores again only those that changed. A part that
 * outgrows its room, or a new one, asks for the parts to be put in order again:
 *
 *     canvas.Take(geometry);  // what was drawn on the canvas since the last time
 *     mesh.Store(part, geometry);
 *     if (mesh.OutOfOrder()) { mesh.BeginOrder(); for (each part, as drawn) mesh.Place(part);
 * mesh.EndOrder(); } canvas.Draw(mesh);
 */
class UIRetainedMesh {
   public:
    struct Part {
        uint32_t first = 0, count = 0, capacity = 0;  // in rectangles
    };

    void Store(Part& part, const UIGeometry& drawn);

    void MarkOutOfOrder() {
        outOfOrder_ = true;
    }  // a part came, went or moved
    bool OutOfOrder() const {
        return outOfOrder_;
    }
    void BeginOrder();
    void Place(Part& part);
    void EndOrder();

    void Draw(float    viewportHeight,
              uint32_t program);  // with the canvas' shader, in use: UICanvas2D::Draw
    void Release();               // what it has on the graphics card; the next Draw sends it again

   private:
    struct Batch {
        uint32_t   texture = 0;
        glm::ivec4 scissor{0};
        UICutsPtr  cuts;
        uint32_t   first = 0, count = 0;
    };
    struct Range {
        uint32_t first = 0, end = 0;
    };

    void MakeBatches();
    void Send();

    UIGeometry         quads_, ordered_;
    std::vector<Batch> batches_;
    std::vector<Range> changed_;  // not on the graphics card yet
    bool               outOfOrder_ = false, batchesChanged_ = false;
    uint32_t           vao_ = 0, vbo_ = 0, ebo_ = 0, room_ = 0;
};

}  // namespace se::ui
