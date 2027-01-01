#pragma once
/**
 * AtlasBaker - Photographs a model from every camera of a ViewGrid into one square atlas, a picture per camera, a few cameras a
 * frame so that the window stays alive.
 *
 * Two textures, rows from the bottom up: the colour (sRGB) with the cut-out in its alpha (Alpha), and the normal in the
 * model's space with the depth in its alpha (1 at the side of the camera, 0.5 in the plane through the model's center).
 * Each picture is parallel (no perspective) and drawn kSamples times larger on each side than it is kept: most leaves are smaller
 * than a texel.
 */
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "TreeModel.h"
#include "ViewGrid.h"
#include "engine/Shader.h"

namespace lab {

enum class AtlasView { Colour, Normal, Depth, Coverage };

// What the colour's alpha says: how much of the texel is covered, or how far its middle is from the outline, kFieldReach texels
// inside it 1, as many outside it 0, 0.5 on it. Read between texels the second gives back the outline's shape, the first a blur.
enum class Alpha { Share, Distance };

struct AtlasCheck {
    int empty   = 0;  // pictures with nothing in them
    int clipped = 0;  // pictures whose model reaches their border
};

class AtlasBaker {
   public:
    static constexpr int kSamples = 8;
    static constexpr int kFieldReach = 2;  // texels

    AtlasBaker();
    ~AtlasBaker();
    AtlasBaker(const AtlasBaker&)            = delete;
    AtlasBaker& operator=(const AtlasBaker&) = delete;

    // `atlasPixels`: the most the atlas may measure on a side; it is what whole pictures fill of it.
    void Start(const TreeModel& tree, const ViewGrid& grid, int atlasPixels, Alpha alpha);
    // Takes the next pictures. True once, when the last one is in.
    bool Step(const TreeModel& tree);
    bool Done() const { return next_ >= grid_.Count(); }
    int  Taken() const { return next_; }

    // The atlas made opaque for the eye, redrawn if anything changed.
    uint32_t Picture(AtlasView view);

    const ViewGrid& Grid() const { return grid_; }
    int             Pixels() const { return pixels_; }
    int             FramePixels() const { return frame_; }
    float           HalfWidth() const { return half_; }  // metres from a picture's middle to its border
    float           TexelSize() const { return 2.0f * half_ / static_cast<float>(frame_); }

    // atlas_colour.png and atlas_normal_depth.png into `folder`. Waits for the GPU. False: one could not be written.
    bool       Save(const std::string& folder) const;
    AtlasCheck Check() const;
    // One of the two textures, RGBA8. Waits for the GPU.
    static constexpr int kColour = 0, kNormalDepth = 1;
    std::vector<uint8_t> Read(int texture) const;

   private:
    struct Target {
        uint32_t framebuffer = 0, textures[2] = {0, 0}, depth = 0;
        void     Make(int pixels, int count, bool withDepth);
        void     Free();
    };

    void Photograph(const TreeModel& tree, const ViewFrame& view);
    void Shrink(int column, int row);

    ViewGrid   grid_{2, Dome::Upper};
    Alpha      alpha_ = Alpha::Distance;
    int        next_ = 4, pixels_ = 0, frame_ = 0, samples_ = kSamples;
    float      half_ = 0.0f;
    glm::vec3  center_{0.0f};
    Target     large_, atlas_, shown_;
    AtlasView  shownView_  = AtlasView::Colour;
    int        shownTaken_ = -1;
    uint32_t   noVertices_ = 0;
    std::unique_ptr<se::Shader> photograph_, shrink_, measure_, show_;
};

}  // namespace lab
