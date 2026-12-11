#pragma once
// A whole scene from a file assimp reads (FBX, glTF, OBJ...): every mesh placed in the world (its
// nodes' transforms applied, in metres), its materials, its lights and its cameras.
//
// The first import keeps a copy of the result beside the file (<file>.sescene); later imports read
// that instead, unless the file's size or time changed or the options differ. A 120 MB FBX takes
// tens of seconds through assimp and under one second from the copy.
//
//   se::ImportedScene scene;
//   std::string why;
//   if (!se::ImportScene("Bistro_v5_2/BistroExterior.fbx", scene, why)) SE_LOG_ERROR("{}", why);
//   for (const auto& m : scene.meshes) ... scene.materials[m.material].albedo ...
#include <cstdint>
#include <glm.hpp>
#include <string>
#include <vector>

namespace se {

struct ImportedMaterial {
    std::string name;
    // Full paths of the maps; empty: none.
    std::string albedo;               // colour; its alpha: coverage (cut out under alphaCutoff)
    std::string normal;               // tangent space
    std::string packed;               // roughness green, metalness blue (its red is not read)
    std::string occlusion;            // ambient occlusion, red (only a map that is one: glTF's)
    std::string emissive;             // glow colour
    glm::vec4   baseColor{1.0f};      // times the colour map
    glm::vec3   emissiveColor{0.0f};  // times the glow map (without one: the glow itself)
    float       emissiveStrength = 1.0f;
    float       roughness = 1.0f, metallic = 0.0f;  // times the packed map
    float       alphaCutoff = 0.0f;  // > 0: cut out where the colour map's alpha is under it
    bool        twoSided    = false;
    bool        seeThrough  = false;  // glass and the like: light passes, drawn mixed
    float       opacity     = 1.0f;
};

struct ImportedMesh {
    std::string            name;
    int                    material = -1;
    std::vector<glm::vec3> positions, normals;
    std::vector<glm::vec4> tangents;  // xyz along u, w: the side v runs on (+1 or -1)
    std::vector<glm::vec2> uvs;       // v up (GL's), as the engine's textures lie
    std::vector<uint32_t>  indices;   // three a triangle
};

struct ImportedLight {
    enum Kind : int { Point = 0, Spot = 1, Directional = 2, Area = 3 };
    std::string name;
    Kind        kind = Point;
    glm::vec3   position{0.0f};
    glm::vec3   direction{0.0f, -1.0f, 0.0f};          // where it shines
    glm::vec3   color{1.0f};                           // linear, times the file's intensity
    float       range      = 0.0f;                     // 0: none given
    float       innerAngle = 0.0f, outerAngle = 0.0f;  // spot: half angles, radians
    glm::vec2   size{0.0f};                            // area: width, height (m)
};

struct ImportedCamera {
    std::string name;
    glm::vec3   position{0.0f}, target{0.0f, 0.0f, -1.0f}, up{0.0f, 1.0f, 0.0f};
    float       fovY = 0.8f;  // radians
};

struct ImportedScene {
    std::vector<ImportedMesh>     meshes;
    std::vector<ImportedMaterial> materials;
    std::vector<ImportedLight>    lights;
    std::vector<ImportedCamera>   cameras;
    glm::vec3                     lo{0.0f}, hi{0.0f};  // bounds of every mesh
    float                         unitScale = 1.0f;    // the file's unit, in metres
    uint64_t                      triangles = 0, vertices = 0;
    bool                          fromCache = false;
};

struct SceneImportOptions {
    // The "specular" map holds occlusion, roughness and metalness (exports made for metal-rough
    // engines, such as the Lumberyard Bistro); false: no packed map from it.
    bool specularIsPacked = true;
    // Metres a unit of the file; 0: the file's own (an FBX's UnitScaleFactor; glTF: 1).
    float scale = 0.0f;
    // Keep the copy beside the file (and read it).
    bool cache = true;
};

bool ImportScene(const std::string& path, ImportedScene& out, std::string& why,
                 const SceneImportOptions& options = {});

}  // namespace se
