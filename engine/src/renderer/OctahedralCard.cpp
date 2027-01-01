// Octahedral impostors' cards (TextureMaterial::kShadingOctahedral) in the scene: a pair of shaders of their own, for the G-buffer and
// for the sun's depth maps. They are lit as every surface kept whole is (KeptSurfaces.cpp): without that they are not drawn.
#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

namespace {
constexpr int kStripsUnit = 21;  // TextureMaterial::ShadingMap's
}

bool SceneRenderer::IsOctahedral(const TextureMaterial* look) { return look && look->Shading == TextureMaterial::kShadingOctahedral; }

bool SceneRenderer::CanDrawOctahedral() {
    if (!octahedralTried_) {
        octahedralTried_ = true;
        try {
            octahedral_ = Shader::CreateFromFiles("assets/shaders/deferred/octahedral.vert", "assets/shaders/deferred/octahedral.frag");
            octahedral_->SetLabel("octahedral");
            if (!octahedral_->Variant("SE_SHADOW")) octahedral_.reset();
        } catch (const std::exception& e) {
            SE_LOG_ERROR("Octahedral impostors' shader: {}", e.what());
            octahedral_.reset();
        }
    }
    const bool can = octahedral_ && CanKeepSurfaces();
    if (!can && !octahedralRefused_) SE_LOG_WARN("Octahedral impostors are not drawn: they need the G-buffer's kept surfaces (SE_KEEP_SURFACES, SetDepthFromGBuffer)");
    octahedralRefused_ = !can;
    return can;
}

void SceneRenderer::BindOctahedral(Shader& shader, const TextureMaterial& look) {
    shader.setVec4("uOctaPlace", look.ShadingParams[0]);
    shader.setVec4("uOctaGrid", look.ShadingParams[1]);
    shader.setVec4("uOctaHow", look.ShadingParams[2]);
    shader.setVec4("uOctaFine", look.ShadingParams[3]);
    shader.setFloat("uOctaFiner", look.ShadingParams[4].x);
    shader.setFloat("uOctaFill", look.ShadingParams[4].y);
    shader.setFloat("uOctaFar", look.ShadingParams[4].z);
    look.Normal->Bind(2);
    shader.setInt("uNormalMap", 2);
    glActiveTexture(GL_TEXTURE0 + kStripsUnit);
    glBindTexture(GL_TEXTURE_2D, look.ShadingMap);
    glActiveTexture(GL_TEXTURE0);
    shader.setInt("uOctaStrips", kStripsUnit);
}

}  // namespace se
