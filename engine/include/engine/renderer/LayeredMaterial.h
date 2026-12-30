#pragma once
/**
 * LayeredMaterial - a surface made of several materials laid one over another by where each point
 * is: its height, its slope, patches of noise. Ground is the case it is made for (sea-floor sand,
 * wet sand, dry sand, forest floor, grass, rock on the steep faces), but anything shaded by place
 * can use it.
 *
 * Each layer is a set of textures: colour, relief (a height map), normal, and ARM (ambient
 * occlusion, roughness, metalness). The layers are laid in order, each over those before it, as
 * much as its rule says (TextureMaterial::Layers, Shading = kShadingLayered):
 *
 *   - Its share by rule: 1 inside its band of height and slope, 0 outside, going over `soft`
 *     at each edge; the edges moved about by noise, so they wander instead of following a contour.
 *   - Where it is between none and all, it is laid first where its own relief is highest (the
 *     tops of the pebbles, the tufts of the grass), or, for a layer that fills hollows (sand,
 *     water-borne silt), where the relief of what is under it is lowest. So the change from one
 *     material to the next is never a smear of both, and never a line: it is the one material
 *     coming up through the other, bump by bump, over the width of the soft edge.
 *   - Wet near the water: darker and glossier below a height (the waves' reach), wandering.
 *
 * No texture is seen to repeat: each is read twice, at two scales and turned, mixed by noise; a
 * layer can be projected three ways on steep faces (no stretching down a cliff). All layers live
 * in two texture arrays: one of colours and ARM (two slices each, and a last one of the noise the
 * rules read), and one of normals; compressed (BC7, and BC5 with z worked out in the shader, kept in the
 * BlockTextureCache) where the device reads that. So a surface with any number of them (up to kMax)
 * binds two. `Debug` shows each layer's share in its own flat colour, to see the rules.
 */
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <string>
#include <vector>

namespace se {

class Shader;

struct MaterialLayerDesc {
    std::string name;
    // Image files; any may be empty (colour: mid grey; height: flat; normal: up; ARM: rough, no metal).
    std::string colour, height, normal, arm;
    float     tile = 4.0f;        // m one repeat of its textures covers
    glm::vec3 tint{1.0f};         // its colour multiplied by this
    // Its colour's mean brought to this (sRGB 0..1, the tint then worked out from the texture's own
    // mean, times `tint`): photographed sets differ in exposure. Below 0: the texture as it is.
    glm::vec3 albedo{-1.0f};
    float     roughness = 1.0f;   // its roughness multiplied by this
    // Where it lies. World height from heightLo to heightHi, fading in and out over heightSoft at
    // each end; slope as the surface's normal.y (1 flat .. 0 a wall) from slopeLo to slopeHi,
    // fading over slopeSoft. `base`: its share wherever the rule gives less (1: a layer under all).
    float heightLo = -1e6f, heightHi = 1e6f, heightSoft = 0.5f;
    float slopeLo = -1.0f, slopeHi = 2.0f, slopeSoft = 0.06f;
    float base = 0.0f;
    // Its edges moved by noise up to 3 x this many soft widths, in patches about 1/noiseScale m across.
    float noise = 0.3f, noiseScale = 0.08f;
    // About this much of the ground inside its bands, in patches of a slower noise (1: all of it).
    float patches = 1.0f;
    bool  fillsHollows = false;   // laid first in the low places of what is under it (else on its own highs)
    bool  triplanar    = false;   // on steep faces, projected along x and z too
    // Painted: its share by rule times the paint's channel `paint` (0..3 LayeredMaterialDesc::paint,
    // 4..7 paint2's)
    // there, the paint's edge (at `paintLevel` of it) going over `paintSoft` of the paint's range and
    // moved by the same noise as the rules' edges. -1: not painted (the rules alone).
    int   paint      = -1;
    float paintSoft  = 0.15f;
    // Lower: the layer reaches further out where the paint thins (a path whole under the leaves
    // that come onto its edge, so the ground under both does not show between them).
    float paintLevel = 0.5f;
    // Painted the other way: where the channel is not (leaves over all but a path painted in it;
    // at the path's edge they come onto it by their relief, as the layers over one another do).
    bool  paintInverse = false;
};

struct LayeredMaterialDesc {
    std::vector<MaterialLayerDesc> layers;  // in order: the first under all the rest
    int   size = 1024;                      // texels a side every texture is brought to
    // How sharp the change from one layer to the next is: the share of the relief's range over
    // which a layer comes up through another (small: crisp, bump by bump; large: soft).
    float blendDepth = 0.18f;
    // Wet: below wetTop (world height), wandering by wetSoft; damp, darker, a little smoother. Dry
    // again below wetBottom (under water: the water darkens it). None: wetTop below -1e5. Below
    // wetGlossTop a film of water on it too, glossy enough to mirror (the swash's reach; keep it
    // narrow: each mirroring pixel traces a reflection).
    float wetTop = -1e6f, wetSoft = 0.3f, wetBottom = -1e6f, wetGlossTop = -1e6f;
    // Where the painted layers lie (a path, a clearing): RGBA, `size` x `size` texels, row by row
    // from the corner (x, z) of `paintRect` along x, over paintRect.z by paintRect.w metres. Off it:
    // no paint. Empty: none.
    std::vector<uint8_t> paint;
    glm::vec4            paintRect{0.0f};
    // Four more channels (4..7), the same size over the same rectangle; read only with `paint`.
    std::vector<uint8_t> paint2;
};

class LayeredMaterial {
   public:
    static constexpr int kMax = 8;

    // Texture units, as layered.glsl binds them.
    static constexpr int kUnit = 14, kNormalUnit = 23;

    // Loads every layer's textures into two arrays (2 slices a layer: colour + height, ARM; the normals).
    // Null, with `error`, when nothing could be made (no layers, more than kMax).
    static std::shared_ptr<LayeredMaterial> Create(const LayeredMaterialDesc& desc, std::string* error = nullptr);
    ~LayeredMaterial();
    LayeredMaterial(const LayeredMaterial&)            = delete;
    LayeredMaterial& operator=(const LayeredMaterial&) = delete;

    const LayeredMaterialDesc& Desc() const { return desc_; }
    uint32_t                   Array() const { return array_; }
    uint32_t                   Normals() const { return normals_; }
    int                        Count() const { return static_cast<int>(desc_.layers.size()); }
    // The rules can be changed after it is made (the textures cannot): they are sent each draw.
    LayeredMaterialDesc& Rules() { return desc_; }

    // Binds the arrays and sends the rules (SceneRenderer does, for a layered submission).
    void Apply(Shader& shader, int debug) const;

    // What the loading found missing or wrong (files not there), one line each.
    const std::vector<std::string>& Warnings() const { return warnings_; }

   private:
    LayeredMaterial() = default;
    LayeredMaterialDesc      desc_;
    uint32_t                 array_ = 0, normals_ = 0;
    std::vector<std::string> warnings_;
    bool                     painted_ = false;   // the paint is the slice after the noise
    bool                     painted2_ = false;  // and paint2 the one after it
    bool                     xyOnly_   = false;  // the normals are kept as x and y
};

}  // namespace se
