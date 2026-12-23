#pragma once
/**
 * BakedSceneDrawing.h - A BakedScene ready to be drawn by the SceneRenderer: its meshes, its materials,
 * its textures and its light on the graphics card, freed with it.
 *
 *   BakedScene scene;
 *   if (!ReadBakedScene("room.bake", scene)) return;
 *   BakedSceneDrawing room(scene);        // the scene itself is not needed after this
 *   room.GiveSky(renderer);
 *   ...
 *   renderer.BeginScene(camera, projection);
 *   room.Submit(renderer);
 *   renderer.EndScene();
 *
 * All its meshes have the same transform, and SceneRenderer::SetOcclusionCullingEnabled tells things apart by
 * where their transforms put them: it has to be off.
 *
 * A program with materials of its own takes the three pieces apart: MakeBakedLight, MakeBakedMesh and
 * PutBakedLight (BakedLight.h).
 */
#include <memory>
#include <vector>

#include <glm.hpp>

#include "engine/lightbake/BakedScene.h"
#include "engine/renderer/BakedLight.h"
#include "engine/renderer/IBLProcessor.h"

namespace se {

class Material;
class SceneRenderer;

class BakedSceneDrawing {
   public:
    // `holdsSunAndLamps`: BakedLight's.
    explicit BakedSceneDrawing(const BakedScene& scene, bool holdsSunAndLamps = true);
    ~BakedSceneDrawing();
    BakedSceneDrawing(const BakedSceneDrawing&)            = delete;
    BakedSceneDrawing& operator=(const BakedSceneDrawing&) = delete;

    void Submit(SceneRenderer& renderer) const;
    // What is seen through the openings and mirrored: the scene's sky, or black where it has none.
    void GiveSky(SceneRenderer& renderer) const;

    // Its light's switches: how it is read, and whether anything is mirrored.
    BakedLight& Light() { return *light_; }

    const glm::vec3& Low() const { return low_; }  // the box round all of it
    const glm::vec3& High() const { return high_; }
    size_t           Triangles() const { return triangles_; }

   private:
    struct Part {
        std::shared_ptr<VertexArray>     mesh;
        std::shared_ptr<TextureMaterial> look;
        float                            radius = 0.0f;
    };
    std::shared_ptr<BakedLight> light_;
    std::shared_ptr<Material>   shading_;
    std::vector<Part>           parts_;
    IBLResult                   sky_;
    glm::vec3                   low_{0.0f}, high_{0.0f};
    size_t                      triangles_ = 0;
};

}  // namespace se
