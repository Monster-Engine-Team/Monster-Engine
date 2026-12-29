#pragma once
/**
 * CloudySky.h - the sky's light with the clouds in it
 *
 * The sky's maps (IBLData) are of the clear air. A cloud keeps the sun's straight light from the ground and spreads it: that
 * light comes from the cloud, wherever it stands in the sky, and is white where the clear sky is blue. Here the layer is
 * marched over the sky map into a cube, and the maps of what a surface receives and mirrors are made from that, a piece a
 * frame, again and again as the clouds drift.
 */

#include <cstdint>

#include "engine/renderer/IBLProcessor.h"

namespace se {

class CloudPass;
struct IBLData;

class CloudySky {
public:
    // SE_CLOUD_SKY=0: the sky's light knows nothing of the clouds (to compare).
    static bool Wanted();

    // The clear sky in use, and the picture's light over the map's (its pre-exposure and how dim it is drawn).
    void SetClear(const IBLData& given, float preExposure);
    // The next piece, within CloudPass::Execute; all of it at once where there is none yet.
    void Advance(CloudPass& clouds);
    // Puts the maps in the place of the clear ones; nothing where there are none.
    void Give(IBLData& sky) const;
    void Release();

private:
    static constexpr int kSize = 128, kFaces = 6;
    void DrawFace(CloudPass& clouds);

    IBLRefresher maps_;
    uint32_t     fbo_ = 0, cube_ = 0;
    int          face_ = 0;
    float        clearUnit_ = 1.0f, clearPreExposed_ = 1.0f;    // of the sky given now
    float        makingUnit_ = 1.0f, makingPreExposed_ = 1.0f;  // of the maps under way
    float        madePreExposed_ = 1.0f;                        // of the maps in use
};

}  // namespace se
