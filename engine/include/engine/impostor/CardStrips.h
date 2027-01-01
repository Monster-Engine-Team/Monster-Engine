#pragma once
/**
 * CardStrips - How wide the impostor's card has to be at each height, for every direction it is seen from: the card is cut in strips
 * that hold what its pictures show and little more, so that trees behind one another do not draw each other's empty corners.
 *
 * The directions are a square grid of cells folded as ViewGrid folds its cameras. In each cell a few directions are tried: what the
 * shader (octahedral.frag) would draw from there is worked out from the pictures' covered texels, each at its depth.
 */
#include <cstdint>
#include <glm.hpp>
#include <vector>

#include "engine/impostor/ViewGrid.h"

namespace se::impostor {

// The atlas in memory: RGBA8, rows from the bottom up, as AtlasBaker::Read gives them.
struct AtlasPixels {
    std::vector<uint8_t> colour, normalDepth;
    int                  size = 0, frame = 0;
};

struct StripOptions {
    int   strips  = 8;     // 0: the whole square, uncut; 1: one box round the outline
    int   blended = 4;     // the shader's (uOctaHow.x): 1 the nearest picture, 2 one picked by each pixel, 3 all blended, 4 all traced
    float relief  = 1.0f;  // the shader's (uOctaHow.y)
    float cutoff  = 0.5f;
    bool  field   = true;  // the alpha is the distance to the outline (Alpha::Distance)
    // The shader's (uOctaFine).
    float soft    = 0.0f;
    int   steps   = 1;
    float miss    = 5.0f;  // m: more than the tree's depth, nothing is refused
    float sharp   = 4.0f;
    float fill    = 1.2f;  // m (uOctaFill)
    float finer   = 1.5f;  // levels (uOctaFiner)
};

// A strip across, a cell down: left, right, and the card's foot and top, in half widths of a picture.
struct StripTable {
    static constexpr int   kCells = 32;  // along each side
    std::vector<glm::vec4> strips;
    int                    across = 1;
    float                  area   = 1.0f;  // of the whole square, over all cells
};

StripTable MeasureStrips(const AtlasPixels& atlas, const ViewGrid& grid, const StripOptions& o);

}  // namespace se::impostor
