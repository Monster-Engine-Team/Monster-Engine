#pragma once
// A scene file drawn as cluster geometry, all of it done by the engine: the file imported
// (SceneImport: FBX, glTF and the rest, kept beside the file), cut by place into pieces of about
// Options::pieceTriangles, each piece's clusters built on the load workers at once (each piece kept
// in the disk cache on its own), each material made a look (DDS maps sent compressed).
//
//   se::ClusterScene street;
//   std::string why;
//   if (!street.Load("Bistro_v5_2/BistroExterior.fbx", {}, why)) SE_LOG_ERROR("{}", why);
//   // each frame, before the renderer chooses what it draws:
//   street.Place(sceneRenderer.Clusters(), shading, glm::mat4(1.0f));
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/ClusterMesh.h"
#include "engine/resources/ModelData.h"
#include "engine/resources/SceneImport.h"

namespace se {

class ClusterRenderer;
class Material;
class Texture;
struct TextureMaterial;

class ClusterScene {
   public:
    struct Options {
        SceneImportOptions import;
        bool     normalGreenDown = false;  // the normal maps are DirectX's (green down the picture)
        float    glow            = 1.0f;   // times what the materials give off
        // Each material whose name starts with the first: its glow also times the second (a file
        // that gives every lamp the same glow, set to what each kind of lamp gives off).
        std::vector<std::pair<std::string, float>> materialGlow;
        uint32_t pieceTriangles  = 65536;  // a piece's size: whole meshes, put together by place
        // The glow is lit by lamps made of it (FindEmitters), each at the middle of what glows:
        // the materials that hold one cast no shadow (TextureMaterial::CastsShadows). Unreal's
        // shadow depths leave translucent glass out in the same way.
        bool     glowIsLamps     = false;
    };
    struct Piece {
        std::vector<ModelVertex> vertices;  // handed to the renderer, then let go
        ClusterMesh              mesh;
        std::vector<std::shared_ptr<TextureMaterial>> looks;  // in its clusters' material numbers
        std::vector<int> materials;                           // the scene's material of each look
        glm::vec3        lo{0.0f}, hi{0.0f};
        uint64_t         triangles = 0;
        int              id        = -1;  // in the renderer
        double           seconds   = 0.0;  // its clusters' build (or read from the disk cache)
    };

    ClusterScene() = default;
    ~ClusterScene();
    ClusterScene(const ClusterScene&)            = delete;
    ClusterScene& operator=(const ClusterScene&) = delete;

    bool Load(const std::string& path, const Options& options, std::string& why);
    // A copy drawn this frame. The first call hands the pieces to `r` (drawn with `shading`, the
    // scene's model material); their vertices are let go then.
    void Place(ClusterRenderer& r, const std::shared_ptr<Material>& shading, const glm::mat4& world,
               bool castsShadows = true);
    // The pieces out of the renderer they were handed to (before it, or the scene, goes).
    void Remove();

    // What the file holds besides its triangles: lights, cameras, materials, bounds. Its meshes are
    // let go once the pieces are built.
    const ImportedScene& Scene() const {
        return scene_;
    }
    const std::vector<Piece>& Pieces() const {
        return pieces_;
    }
    uint64_t Triangles() const {
        return scene_.triangles;
    }
    double ImportSeconds() const {
        return importSeconds_;
    }
    double BuildSeconds() const {
        return buildSeconds_;
    }

   private:
    std::shared_ptr<TextureMaterial> Look(const ImportedMaterial& m);
    std::shared_ptr<Texture>         Tex(const std::string& path);

    Options                                       options_;
    ImportedScene                                 scene_;
    std::vector<Piece>                            pieces_;
    std::vector<std::shared_ptr<TextureMaterial>> looks_;  // by the scene's material
    std::vector<std::pair<std::string, std::shared_ptr<Texture>>> textures_;
    ClusterRenderer*                                              handedTo_ = nullptr;
    double importSeconds_ = 0.0, buildSeconds_ = 0.0;
};

}  // namespace se
