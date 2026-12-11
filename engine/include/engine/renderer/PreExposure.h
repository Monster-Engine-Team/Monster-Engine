#pragma once
// The renderer's pre-exposure (SceneRenderer::SetPreExposure), for what sets up its own uniforms
// away from it: a material's glow is light like any other and is scaled by it on the way in.
namespace se {

float PreExposure();

}  // namespace se
