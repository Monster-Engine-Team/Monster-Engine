#pragma once
// What a frame is made of, written to files for a path tracer to light the same scene (SE_STAGE_SCENE=1, beside
// StageDump's layers): scene.json says what is in scene.bin.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se {

class VertexArray;
struct TextureMaterial;

class SceneDump {
   public:
    // Asked for by SE_STAGE_SCENE=1, of the frame whose layers are written.
    static bool Wanted();
    // SE_LIGHT_PARTS=<sun>,<sky>,<lamps>: what each kind of light is multiplied by, to see one alone.
    struct LightParts {
        float sun = 1.0f, sky = 1.0f, lamps = 1.0f;
    };
    static const LightParts& Parts();
    // SE_GLOSS=0: no surface mirrors anything, to see the matt light alone.
    static bool Matt();

    explicit SceneDump(const std::string& folder);
    ~SceneDump();

    struct Placed {
        const VertexArray*       mesh = nullptr;
        const TextureMaterial*   look = nullptr;
        glm::vec4                colour{1.0f};  // where there is no look
        glm::vec3                glow{0.0f};
        const char*              kind  = "";    // "mesh", "batch", "instanced"
        bool                     seen  = true;  // false: drawn into the shadow maps alone
        bool                     casts = true;
    };
    // Its copies' transforms, each with its share of the pixels in [0][3] as SubmitBatch keeps it.
    void Add(const Placed& placed, const glm::mat4* transforms, size_t count);
    // What the frame draws that is not written here.
    void LeaveOut(const std::string& what, size_t count);
    void Camera(const glm::mat4& view, const glm::mat4& projection);
    void Sun(const glm::vec3& to, const glm::vec3& light);
    // A cube of the sky's radiance, its six faces in OpenGL's order, times `scale`.
    void Sky(uint32_t cubemap, float scale);

   private:
    uint64_t    Write(const void* data, size_t bytes);  // where it starts in scene.bin
    int         MeshOf(const VertexArray& mesh);        // -1: it cannot be read
    int         LookOf(const Placed& placed);
    std::string Text() const;

    std::filesystem::path              folder_;
    FILE*                              bin_ = nullptr;
    uint64_t                           at_  = 0;
    std::map<const VertexArray*, int>  meshes_;
    std::vector<std::string>           meshText_, lookText_, placedText_, otherText_;
    std::map<std::string, size_t>      leftOut_;
};

}  // namespace se
