#pragma once
/**
 * BakedScene - A place whose light was worked out before the program runs: its surfaces, what they are
 * made of, and the light that falls on them, whole (from the sky, from what glows, from the lamps, and
 * off every surface in turn). Drawing it traces nothing.
 *
 * "Light" is irradiance over pi: what a white matt surface sends back. A surface shows its albedo times
 * the light. A closed box whose walls glow with 1 and reflect nothing holds 1.
 *
 * The bake cuts some triangles (along thin walls, and where the map is finer), so the meshes here take
 * the place of the ones that were baked.
 */
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <glm.hpp>
#include <gtc/type_precision.hpp>

namespace se {

// How a texel says what the light is along another normal, as a normal map asks. The numbers are those
// the shaders use.
enum class BakedLean : uint32_t {
    None   = 0,
    Ahd    = 1,  // [0]: the way most of the light comes from, in rgb, and its share in a
    LumaSh = 2,  // [0]: first harmonics of the luminance over its mean, in rgb
    RgbSh  = 3,  // [0], [1], [2]: the x, y and z of the first harmonics of red, green and blue
};
constexpr int BakedLeanMaps(BakedLean lean) {
    return lean == BakedLean::None ? 0 : lean == BakedLean::RgbSh ? 3 : 1;
}

struct BakedMaterial {
    std::string name;
    glm::vec3   albedo{0.5f};
    glm::vec3   glow{0.0f};       // radiance
    int32_t     texture = -1;     // multiplies the albedo
    bool        cutout  = false;  // nothing is there where the texture's alpha is under a half
};

struct BakedTexture {
    int32_t                 width = 0, height = 0;
    std::vector<glm::vec4> texels;  // linear; the first row is v = 0
};

struct BakedMesh {
    std::string            name;
    int32_t                material = 0;
    int32_t                source   = 0;  // the mesh of the scene that was baked it is a part of: a bake cuts meshes in several
    std::vector<glm::vec3> position, normal;
    std::vector<glm::vec2> uv;
    std::vector<uint32_t>  index;  // counter-clockwise from outside
    // Where each vertex is in the map. Empty for a mesh whose triangles are finer than a texel: it keeps
    // its light at its vertices, in the two below, one a vertex, laid out as the map's.
    std::vector<glm::vec2>                 lightUv;
    std::vector<glm::u16vec4>              vertexLight;
    std::array<std::vector<glm::u8vec4>, 3> vertexLean;
};

struct BakedScene {
    std::string                name;
    std::vector<BakedMaterial> materials;
    std::vector<BakedTexture>  textures;
    std::vector<BakedMesh>     meshes;
    // The map. Texel (0, 0) has its middle at (0.5 / width, 0.5 / height). It is made to be read with the
    // cubic B-spline (four bilinear reads), not with one bilinear read.
    int32_t                                 width = 0, height = 0;
    BakedLean                               lean = BakedLean::LumaSh;
    std::vector<glm::u16vec4>               light;     // half floats, for GL_RGBA16F; a is 1 where there is light
    std::array<std::vector<glm::u8vec4>, 3> leanMaps;  // d * 0.5 + 0.5, for GL_RGBA8; the first BakedLeanMaps(lean)
    // What is seen through the openings: latitude and longitude, linear radiance, the first row straight down.
    BakedTexture sky;
    // A view to start from.
    glm::vec3 from{0.0f, 1.0f, 3.0f}, at{0.0f};
    float     fov = 60.0f;  // degrees, bottom to top
};

// One file, everything in it. False: it cannot be written; or it is missing, cut short, or of another version.
bool WriteBakedScene(const BakedScene& scene, const std::string& path);
bool ReadBakedScene(const std::string& path, BakedScene& scene);

}  // namespace se
