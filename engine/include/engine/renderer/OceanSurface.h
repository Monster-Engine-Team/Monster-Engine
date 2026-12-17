#pragma once
/**
 * OceanSurface - the mesh open water is drawn with, moved by its swells (OceanWaves) on the GPU.
 *
 * One square grid round the eye, its points `spacing` m apart under it and further apart outwards
 * (about as many on the screen near and far), out to `reach`: each frame it is put under the eye,
 * moved in steps of `spacing` so that the points near the eye stay where the water is (no swimming).
 * model.vert moves each point where its water is now (ocean_waves.glsl), leaving out waves too
 * short for the points there; the shading works the waves' slope out per pixel from where the
 * water is at rest (handed on in its texture coordinate), so near and far are equally sharp.
 * Points off the water's bounds are held at its edge. What the floor does to each wave near a shore
 * (OceanWaves::Shape) goes to the shaders as a storage buffer (binding 7), read in both stages.
 *
 * A TextureMaterial with Shading kShadingWater and its Ocean set to this is drawn so: Submit the
 * top (seen from over the water) and the underside (from under it) with Transform(eye).
 */
#include <memory>

#include <glm.hpp>
#include "engine/physics/OceanWaves.h"

namespace se {

class Shader;
class VertexArray;

class OceanSurface {
   public:
    static std::shared_ptr<OceanSurface> Create(const OceanWaves& waves, float spacing = 0.25f, float reach = 4000.0f, int cells = 256);
    ~OceanSurface();
    OceanSurface(const OceanSurface&)            = delete;
    OceanSurface& operator=(const OceanSurface&) = delete;

    const OceanWaves& Waves() const { return waves_; }
    // Change the waves (their number and the floor's grid stay as made; a new floor is uploaded).
    void SetWaves(const OceanWaves& waves);

    glm::mat4 Transform(const glm::vec3& eye) const;
    const std::shared_ptr<VertexArray>& Top() const { return top_; }
    const std::shared_ptr<VertexArray>& Under() const { return under_; }
    int Points() const { return points_; }

    // The waves' uniforms, the floor's texture (unit 32, read by the vertex shader only) and the
    // shore's grid (a layered texture on unit 40, each layer filtered by the sampler).
    void Apply(Shader& shader) const;
    static constexpr int kShoreUnit = 40;
    // The share of the shore's grid where every wave is as on the deep sea (read there as without
    // the shore: the shader skips the grid's wave layers).
    float DeepShare() const { return deepShare_; }
    static void Off(Shader& shader);  // a surface without swells

   private:
    OceanSurface() = default;
    void UploadFloor();
    void UploadShore();

    OceanWaves                   waves_;
    std::shared_ptr<VertexArray> top_, under_;
    float                        near_ = 0.25f;
    int                          points_ = 0;
    uint32_t                     floorTex_ = 0;
    uint32_t                     shoreTex_ = 0;
    float                        deepShare_ = 0.0f;
    const OceanShore*            shoreUp_  = nullptr;  // the shore the buffer holds
};

}  // namespace se
