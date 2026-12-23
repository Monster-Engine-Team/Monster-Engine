#pragma once
/**
 * BakedLight.h - The light of a BakedScene as the model shader reads it (include/baked_light.glsl)
 *
 *   BakedScene scene;
 *   ReadBakedScene("room.bake", scene);
 *   const auto light = MakeBakedLight(scene, true);              // once: the map on the graphics card
 *   const auto mesh  = MakeBakedMesh(scene, scene.meshes[0]);    // with its place in the map
 *   PutBakedLight(*material, light);                             // on a material of any kind
 *   renderer.Submit(mesh, shading, transform, true, true, 1.0f, material);
 *
 * Nothing that stands still is lit twice: where a surface has baked light, the light probes, the screen
 * probes, the sky's diffuse light and the ambient occlusion are left out. What it mirrors stays.
 */
#include <cstdint>
#include <memory>

#include "engine/lightbake/BakedScene.h"

namespace se {

struct TextureMaterial;
class VertexArray;

struct BakedLight {
    uint32_t  Map  = 0;  // GL_RGBA16F, light over pi. 0: the place keeps all its light at its vertices
    uint32_t  Lean = 0;  // GL_TEXTURE_2D_ARRAY, GL_RGBA8, a layer for each of BakedLeanMaps(Kind). 0: none
    int       Width = 0, Height = 0;
    BakedLean Kind = BakedLean::None;
    // Whether the sun and the lamps are in it. true: those the renderer draws give these surfaces no diffuse
    // light, nor does anything else. false: they are drawn on top of it with their shadows, and so is what
    // moving things bounce (SetScreenBounce, SetLocalGi).
    bool HoldsSunAndLamps = true;
    // What these surfaces mirror: the sky, the room's probe, the screen, and the highlights of the drawn lights.
    bool Reflections = true;
    // The map read with the cubic B-spline it is made for; false: one bilinear read.
    bool Cubic = true;

    BakedLight() = default;
    ~BakedLight();
    BakedLight(const BakedLight&)            = delete;
    BakedLight& operator=(const BakedLight&) = delete;
};

// The scene's map, uploaded. One for all the materials of the place: its switches change them all.
std::shared_ptr<BakedLight> MakeBakedLight(const BakedScene& scene, bool holdsSunAndLamps);

// One of its meshes with its place in the map (a_LightUV), or with its light at its vertices (attributes 6 on:
// such a mesh is not made cluster geometry). `tangents`: worked out from its uv, for a normal map; without,
// the shader finds them from pixel to pixel.
std::shared_ptr<VertexArray> MakeBakedMesh(const BakedScene& scene, const BakedMesh& mesh, bool tangents = false);

// Gives a material that light, in place of the TextureMaterial::Lightmap it may have had. For meshes from
// MakeBakedMesh; a vertex whose a_LightUV is -1 has none and is lit as anything else.
void PutBakedLight(TextureMaterial& material, std::shared_ptr<const BakedLight> light);

}  // namespace se
