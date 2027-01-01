#pragma once

#include <memory>
#include <string>

namespace se {
class Scene;
class SceneRenderer;
class Material;
class FoliageCells;

/** @brief One species and its spatial placement stream, shared by scene and game cameras. */
struct FoliageComponent {
    std::string                   File, Placements;
    float                         Reach = 20.f, Fade = 3.f, Spread = 0.f, ShadowReach = 0.f;
    int                           ResidentCopies = 1024, ShadowCopies = 256;
    // FullDensity is the radius in metres before thinning starts. Zero preserves range-only layers.
    float                         FullDensity = 0.f, Growth = 1.f;
    bool                          Enabled = true, Wind = false;
    std::shared_ptr<FoliageCells> Cells;

    void        Reload();
    static void Submit(Scene& scene, SceneRenderer& renderer,
                       const std::shared_ptr<Material>& fallback);
};
}  // namespace se
