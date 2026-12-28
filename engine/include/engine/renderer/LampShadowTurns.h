#pragma once
// Which lamps hold the shadow maps while more ask than there are (SE_SHADOW_FADE=1). A lamp put out by a larger one fades
// first, and the larger one waits for the map and fades in: no shadow comes or goes in one frame. Settled once nothing changes.

#include <vector>

#include <glm.hpp>

namespace se {

class LampShadowTurns {
public:
    struct Lamp {
        int   light = -1;  // its place in the list of lamps
        float fade  = 0.0f;
    };

    // `wanted`: the best `most` at most, the best first, with the fade each deserves. `places`: where every lamp stands now,
    // by its place in the list. Returns who has a map this frame, and how much of its shadow is drawn.
    const std::vector<Lamp>& Settle(const std::vector<Lamp>& wanted, const std::vector<glm::vec3>& places, int most, float seconds);

private:
    void Follow(const std::vector<glm::vec3>& places);

    std::vector<Lamp>      held_;
    std::vector<glm::vec3> at_;  // where each of held_ stood
    bool                   full_ = false;
};

}  // namespace se
