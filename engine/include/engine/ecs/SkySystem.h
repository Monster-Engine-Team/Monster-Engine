#pragma once
/**
 * SkySystem.h - draws the sky a scene's SkyComponent asks for, and lights the scene with it.
 * RenderSystem calls it: a game only adds the component.
 */
#include "engine/core/Api.h"

namespace se {

class Scene;
class SceneRenderer;

class SE_API SkySystem {
   public:
    // After the scene's directional light is given to the renderer. What the renderer was set to
    // before the first sky is put back when a scene without one is drawn.
    static void Apply(Scene& scene, SceneRenderer& renderer);
    static void Shutdown();
};

}  // namespace se
