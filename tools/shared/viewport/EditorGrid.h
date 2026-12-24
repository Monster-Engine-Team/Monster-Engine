#pragma once
/**
 * EditorGrid.h - Infinite ground grid rendered via fragment shader.
 *
 * On the Y=0 plane, up to the horizon wherever the camera is. The cells grow by ten with the
 * distance, so that the lines never crowd. The X and Z axes have colors of their own.
 */

#include <memory>
#include <glad/glad.h>
#include <glm.hpp>

#include "engine/Shader.h"

namespace mst {

class EditorGrid {
   public:
    EditorGrid();
    ~EditorGrid();

    void Render(const glm::mat4& view, const glm::mat4& projection);
    // Over a finished picture of that size, hidden by what its depth has in front (0: by nothing).
    void RenderOver(const glm::mat4& view, const glm::mat4& projection, GLuint depth, const glm::vec2& size);

    void SetGridSize(float size) { gridSize_ = size; }
    void SetGridColor(const glm::vec3& color) { gridColor_ = color; }
    void SetAxisColors(const glm::vec3& xColor, const glm::vec3& zColor) {
        axisXColor_ = xColor;
        axisZColor_ = zColor;
    }

   private:
    void CreateGridMesh();
    void Draw(const glm::mat4& view, const glm::mat4& projection, GLuint depth, const glm::vec2& size);
    void LoadShader();

    std::shared_ptr<se::Shader> shader_;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint ebo_ = 0;
    int indexCount_ = 0;

    float gridSize_ = 1.0f;
    glm::vec3 gridColor_{0.5f, 0.5f, 0.5f};
    glm::vec3 axisXColor_{0.8f, 0.2f, 0.2f};
    glm::vec3 axisZColor_{0.2f, 0.2f, 0.8f};
};

}  // namespace mst
