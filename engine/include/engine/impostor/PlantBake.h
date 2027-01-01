#pragma once
/**
 * PlantBake - Everything an impostor needs that is slow to work out: the two pictures and the card's strips. BakePlant keeps it
 * on disk (se::DiskCache, "octahedral") by the model's files, its materials and the options, so that a model is photographed once.
 */
#include <string>

#include "engine/impostor/AtlasBaker.h"
#include "engine/impostor/CardStrips.h"
#include "engine/impostor/Plant.h"

namespace se::impostor {

struct PlantBake {
    AtlasPixels pixels;
    StripTable  strips;
    float       halfWidth = 0.0f;  // m from a picture's middle to its border
    bool        fromDisk  = false;

    float TexelSize() const { return 2.0f * halfWidth / static_cast<float>(pixels.frame); }
};

struct PlantBakeOptions {
    int          side  = 12;    // cameras along each side of the grid
    int          atlas = 2048;  // pixels a side
    StripOptions card;
    std::string  file;  // the model's own. Empty, or one that cannot be read: nothing is kept on disk
};

// What a finished baker holds, read back and its strips measured.
PlantBake Develop(const AtlasBaker& baker, const StripOptions& o);
PlantBake BakePlant(const Plant& plant, const PlantBakeOptions& o);

}  // namespace se::impostor
