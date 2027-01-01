#pragma once

#include <glm.hpp>
#include <memory>

namespace se {

class Texture;
class LayeredMaterial;
class OceanSurface;
struct BakedLight;

// DEPRECATED: Use MaterialInstance with MaterialDefinition instead
// This struct is kept for backward compatibility during migration
// See: engine/include/engine/renderer/MaterialInstance.h
struct [[deprecated("Use MaterialInstance instead")]] TextureMaterial {
    std::shared_ptr<Texture> Albedo;
    std::shared_ptr<Texture> Normal;
    std::shared_ptr<Texture> Specular;
    std::shared_ptr<Texture> AO;
    std::shared_ptr<Texture> Emissive;
    std::shared_ptr<Texture> Roughness;
    std::shared_ptr<Texture> Metallic;

    glm::vec4 BaseColor{1.0f};
    glm::vec3 EmissiveColor{0.0f};
    // What the colour map is multiplied by (linear, 0..1). TintOf: the material this one is, but for
    // its Tint and BaseColor (a map must be set): cluster geometry draws all the tints of one
    // material with one command, each in its own colour (ClusterRenderer::Group).
    glm::vec3 Tint{1.0f};
    std::shared_ptr<TextureMaterial> TintOf;
    float MetallicFactor = 0.0f;
    float RoughnessFactor = 0.5f;
    float Shininess = 32.0f;
    // The rest of the standard model (all off at these values).
    float Reflectance = 0.5f;          // of a dielectric at normal incidence: 0.5 is the common 4%
    float ClearCoat = 0.0f;            // a clear layer over it (car paint, lacquer): 0..1
    float ClearCoatRoughness = 0.0f;
    float Anisotropy = 0.0f;           // highlights stretched along the tangent (brushed metal): -1..1
    glm::vec3 SheenColor{0.0f};        // the soft glow of cloth at grazing angles
    float SheenRoughness = 0.0f;
    // Light that goes a little way into the surface and comes out near by (skin, rubber, wax):
    // its colour in there (zero: none), and how thin the thing is where light shows through it
    // from behind (0 not at all, 1 an ear). Read by the characters' shader.
    glm::vec3 SubsurfaceColor{0.0f};
    float SubsurfaceThin = 0.0f;
    // The light of a BakedScene (BakedLight.h, PutBakedLight), one object for all the materials of the
    // place, read with the mesh's own coordinates for it (a_LightUV, attribute 5; a vertex with a
    // negative one has none). None: no such light.
    std::shared_ptr<const BakedLight> Baked;
    // Clear glass: the share of what is behind it the pane lets through (0: not glass; float glass
    // about 0.9). Drawn after everything else, blended, never into the depth or the shadows.
    float Glass = 0.0f;
    // The dirt on it: dust in patches and the streaks of a cloth, that catch the light (0: clean).
    float GlassDirt = 0.0f;
    // The colour of what it lets through, looked at straight on (Unreal's thin translucent
    // TransmittanceColor, times Glass): the light goes 1 / cos further through it at a slant, so
    // a pane seen edgewise and a bottle at its rims are deeper in colour.
    glm::vec3 GlassTint{1.0f};
    // How what is behind it is bent (Unreal's refraction modes): true, a solid piece (a bottle, a
    // ball, a lens), by its whole shape (by the index of refraction, 1.5 for a 4 % mirror at
    // normal incidence); false, a sheet (a pane, a car window), only by how its face waves (the
    // pixel normal's offset from the mesh's: a flat sheet lets what is behind it through unbent).
    bool GlassSolid = false;
    // How the surface is shaded (model.frag). 0: the standard model with the fields above.
    // 1 (terrain): ground whose finish is worked out from where it is (height over the water,
    // slope, noise): dry and wet sand, grass, rock, a sea floor with caustics.
    // 2 (water): an open water surface: waves, what is under it seen through it by depth, the
    // sky and the scene mirrored, the sun's glint, foam where it is shallow. Drawn after
    // everything else, as glass is, and laid into the depth afterwards. Params: see model.frag.
    int       Shading = 0;
    glm::vec4 ShadingParams[6]{};
    // A texture the shading reads over a rectangle of the ground plan, x from Rect.x over 1/Rect.z
    // metres, z from Rect.y over 1/Rect.w (water: the ripples and the foam that what goes on in it
    // leaves on it; RGBA: height m, foam 0..1, slope along x, slope along z). Made and rewritten
    // by the caller (SceneRenderer::CreateShadingMap). 0: none. Unit 21.
    uint32_t  ShadingMap = 0;
    glm::vec4 ShadingMapRect{0.0f};
    // A tiling picture of the finish's fine detail, repeated every ShadingDetailScale m (water:
    // foam, its red how thick the bubbles lie). 0: none (made from noise). Unit 22.
    uint32_t ShadingDetail = 0;
    float    ShadingDetailScale = 4.0f;
    // 4 (layered): several textured materials laid over one another by height, slope and noise,
    // each coming up through the one under it by its relief (LayeredMaterial.h). Unit 14.
    // ShadingParams[5].w: caustics under the water, as for the terrain (0 none).
    std::shared_ptr<LayeredMaterial> Layers;
    int                              LayersDebug = 0;  // 1: each layer's share in a flat colour; 2 + k: white where layer k shows, black elsewhere
    // Water (2) with swells: the mesh is moved by them on the GPU and the shading takes its slope
    // and its whitecaps from them (OceanSurface.h; draw its own mesh). None: a flat surface.
    std::shared_ptr<OceanSurface> Ocean;
    // 5 (impostor): a flat card turned to the eye, its picture one of an atlas's views (Impostor.h);
    // ShadingParams[0]: the upright axis's x, z, the card's half width, its foot's y; [1]: its top's
    // y, the atlas's columns and rows, the views.
    // A fixed pane's linear radiance in ShadingMap. Params: [0] outward axis and plane
    // distance, [1,2] right/up divided by the respective half-FOV tangent, [3].x plane tolerance.
    static constexpr int kShadingWindow = 6;
    // 7 (octahedral impostor): a card that shows a model from any side, blended from the three nearest of the views it was
    // photographed from, at the model's own depth (octahedral.vert). Albedo: the atlas, its alpha what is covered; Normal: the
    // model's normals, its alpha how near the camera; ShadingMap: the card's strips. Params: see octahedral.glsl.
    static constexpr int kShadingOctahedral = 7;
    static constexpr int kShadingTerrain = 1, kShadingWater = 2, kShadingFoliage = 3, kShadingLayered = 4, kShadingImpostor = 5;

    // Cut out where the colour map's alpha is under this (leaves, blades of grass, a wire fence):
    // not drawn there, in the picture, the G-buffer or the sun's shadow. 0: drawn whole.
    float SpecularWeight = 1.0f;  // dielectric lobe weight, including grazing angles
    float AlphaCutoff = 0.0f;
    // Both faces drawn, each lit from its own side (a leaf, a sheet). false: the back face culled.
    bool TwoSided = false;
    // Drawn into the shadow maps. Off for what glows where a lamp made of that glow stands inside
    // it (ClusterScene::Options::glowIsLamps): the lantern's glass would stand between its lamp and
    // all the lamp lights.
    bool CastsShadows = true;
    // Sunlight through it from behind (a leaf, paper): what comes through over what its front
    // would reflect, in its own colour. 0: none.
    float Translucency = 0.0f;
    // Leaves and needles measured from 400 to 700 nm let through 0.50 to 0.75 of what they reflect
    // (Majasalmi and Bright 2019, doi 10.5194/gmd-12-3923-2019, table 3: the mean of its seven rows).
    static constexpr float kLeafTranslucency = 0.6f;
    // How the normal map is stored (bits): 1 two channels (x, y: BC5), z made from them; 2 green
    // pointing down the picture (DirectX's convention). 0: three channels, green up.
    int NormalFormat = 0;
    // One map of occlusion (red), roughness (green) and metalness (blue), as glTF packs them.
    // Where set, it stands for the separate AO, roughness and metallic maps.
    std::shared_ptr<Texture> Packed;

    bool HasAlbedo() const { return Albedo != nullptr; }
    bool HasNormal() const { return Normal != nullptr; }
    bool HasSpecular() const { return Specular != nullptr; }
    bool HasAO() const { return AO != nullptr; }
    bool HasEmissive() const { return Emissive != nullptr; }
    bool HasRoughness() const { return Roughness != nullptr; }
    bool HasMetallic() const { return Metallic != nullptr; }
    
    bool HasAnyTexture() const {
        return HasAlbedo() || HasNormal() || HasSpecular() || HasAO() ||
               HasEmissive() || HasRoughness() || HasMetallic() || Packed != nullptr;
    }
    // Drawn with the cut-out variant of its shader (SE_CUTOUT): discards, both faces, light through.
    bool Cutout() const { return AlphaCutoff > 0.0f || TwoSided || Translucency > 0.0f; }
};

}  // namespace se
