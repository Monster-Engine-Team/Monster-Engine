#pragma once
/**
 * PatchReader - The mean colour of up to kMost quads of the picture (a colour chart's patches), at each point of the chain.
 */
#include <array>
#include <glad/glad.h>
#include <glm.hpp>
#include <memory>
#include <vector>

#include "engine/renderer/LateReadback.h"

namespace se {

class ComputeShader;

class PatchReader {
   public:
    static constexpr int kMost = 32;
    enum class Point { Light, Picture, Count };  // before the grading and the tone curve; after everything

    // A quad on the screen, 0 to 1 from the bottom left: its middle, and from there to its right side and to its top.
    struct Quad {
        glm::vec2 middle{0.0f}, right{0.0f}, up{0.0f};
        bool      seen = false;
    };
    struct Mean {
        glm::vec3 colour{0.0f};
        bool      valid = false;
    };

    ~PatchReader() { Release(); }
    // The quads of the next picture; none: nothing is measured.
    void Set(const std::vector<Quad>& quads) { quads_ = quads; }
    bool Any() const { return !quads_.empty(); }
    void Measure(GLuint picture, const glm::uvec2& size, Point point);
    void Read();  // waits for the GPU
    // The same without waiting: asked for now, and taken once it is there (true).
    void AskLate();
    bool TakeLate();
    void Release();

    const Mean& At(Point point, int quad) const { return means_[static_cast<size_t>(point)][static_cast<size_t>(quad)]; }

   private:
    void Keep(const std::vector<glm::vec4>& all);

    std::shared_ptr<ComputeShader>                                             shader_;
    GLuint                                                                     buffer_ = 0;
    LateReadback                                                               late_;
    std::vector<Quad>                                                          quads_;
    std::array<std::array<Mean, kMost>, static_cast<size_t>(Point::Count)> means_;
};

}  // namespace se
