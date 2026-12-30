#pragma once
/**
 * StillParts.h - The parts of some models that stand still, kept as they were placed: placed again whole the next
 * frames, without going through SceneRenderer::Submit one by one (BeginStill, EndStill, SubmitStill).
 */
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <vector>

#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/VertexArray.h"

namespace se {

struct StillParts {
    // The copies of one mesh with one look.
    struct Part {
        std::shared_ptr<VertexArray>              mesh;
        ClusterRenderer::Look                     look;
        int                                       number = -1;  // the mesh's in the ClusterRenderer
        std::vector<glm::mat4>                    worlds;
        std::vector<VertexArray::PlacesKept::One> places;  // as SceneRenderer::TrackMover left them
        glm::vec4                                 sphere{0.0f};
        float                                     scale = 1.0f;  // of the largest copy
    };
    std::vector<Part>       parts;
    ClusterRenderer::Placed placed;
    bool                    whole      = false;  // all of them were placed as clusters, and none moves
    uint32_t                generation = 0;      // ClusterRenderer::Generation
    float                   wind       = 0.0f;   // what the plants' reach was asked for
    bool                    tracked    = false;  // whether movers were looked for
};

}  // namespace se
