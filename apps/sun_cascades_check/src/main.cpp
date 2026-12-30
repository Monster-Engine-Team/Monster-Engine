// sun_cascades_check: every point of a cascade's slice is in its map, with room towards the sun for
// what shades it; the near four are the same whether the far ones are there or not; and there are
// none where the shadows end with the near. And what is left of a map kept from the last frame.
#include <cmath>
#include <cstdio>
#include <gtc/matrix_transform.hpp>

#include "engine/Camera.h"
#include "engine/renderer/CascadedShadowMap.h"

namespace {

int failed = 0;

void Check(bool good, const char* what) {
    std::printf("%s %s\n", good ? "ok  " : "FAIL", what);
    failed += good ? 0 : 1;
}

// How far outside the map's box the worst point of the slice's ball is (0: all in), and of the
// balls `up` metres nearer the sun.
float Outside(const se::CascadeData& c, const glm::vec3& way, float up) {
    float worst = 0.0f;
    for (int a = 0; a < 32; ++a)
        for (int b = 0; b <= 16; ++b) {
            const float     turn = 6.2831853f * a / 32.0f, tilt = 3.1415927f * b / 16.0f;
            const glm::vec3 at =
                c.Center + c.Radius * glm::vec3(std::sin(tilt) * std::cos(turn), std::cos(tilt),
                                                std::sin(tilt) * std::sin(turn));
            const glm::vec4 p = c.ViewProjection * glm::vec4(at - way * up, 1.0f);
            for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(p[k]) - 1.0f);
        }
    return worst;
}

}  // namespace

int main() {
    constexpr float kNear = 100.0f, kFar = 1600.0f;
    constexpr float kTexels =
        4.0f / 2048.0f;  // the map is moved to whole texels: so much may stick out
    se::CascadedShadowMap far0, near0, equal;
    bool                  holds = true, shades = true, same = true, spreads = true;
    for (const glm::vec3& at : {glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(812.0f, 90.0f, -1437.0f)})
        for (float height : {0.05f, 0.3f, 0.77f, 0.99f})
            for (float turn = 0.0f; turn < 6.2f; turn += 0.7f) {
                const Camera    camera(at);
                const float     across = std::sqrt(1.0f - height * height);
                const glm::vec3 way(across * std::cos(turn), -height, across * std::sin(turn));
                far0.CalculateCascades(camera, way, 1.78f, kNear, kFar);
                near0.CalculateCascades(camera, way, 1.78f, kNear, 0.0f);
                for (int c = 0; c < far0.Count(); ++c) {
                    const se::CascadeData& one = far0.GetCascade(c);
                    holds                      = holds && Outside(one, way, 0.0f) <= kTexels;
                    shades                     = shades && Outside(one, way, one.Radius) <= kTexels;
                    if (c < near0.Count())
                        same = same && one.ViewProjection == near0.GetCascade(c).ViewProjection;
                    if (c > 0)
                        spreads = spreads && one.SplitDepth > far0.GetCascade(c - 1).SplitDepth;
                }
            }
    equal.CalculateCascades(Camera(glm::vec3(0.0f)), glm::vec3(0.0f, -1.0f, 0.0f), 1.78f, kNear,
                            kNear);
    Check(far0.Count() == se::CASCADE_COUNT &&
              std::abs(far0.GetCascadeSplit(se::CASCADE_COUNT - 1) - kFar) < 1.0f,
          "the last map goes as far as asked");
    Check(near0.Count() == se::NEAR_CASCADES && equal.Count() == se::NEAR_CASCADES,
          "no far map where the shadows end with the near ones");
    Check(holds, "each map holds its slice, wherever the eye and the sun are");
    Check(shades, "... and as much again towards the sun");
    Check(same, "the near maps do not change with the far ones");
    Check(spreads, "each goes further than the one before");
    using Map = se::CascadedShadowMap;
    Check(Map::KeptShare({0.0f, 0.0f}, 2048) == 1.0f && Map::KeptShare({-512.0f, 0.0f}, 2048) == 0.75f,
          "a map moved a quarter over keeps the rest");
    Check(Map::KeptShare({2048.0f, 0.0f}, 2048) == 0.0f &&
              Map::KeptShare({-2658.0f, 9000.0f}, 2048) == 0.0f &&
              Map::KeptShare({1e12f, -1e12f}, 2048) == 0.0f,
          "... and nothing once moved past its edge, on both sides at once too");
    std::printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed ? 1 : 0;
}
