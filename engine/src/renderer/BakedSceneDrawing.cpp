#include "engine/renderer/BakedSceneDrawing.h"

#include <algorithm>
#include <cmath>

#include "engine/renderer/PBRMaterial.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/MaterialManager.h"

namespace se {

namespace {

// In bytes, as the model shader reads a colour map: it takes them to the power 2.2.
std::shared_ptr<Texture> ColourMap(const BakedTexture& from, bool cutout, const std::string& name) {
    std::vector<uint8_t> bytes;
    bytes.reserve(from.texels.size() * 4);
    for (const glm::vec4& t : from.texels) {
        for (int k = 0; k < 3; ++k) bytes.push_back(static_cast<uint8_t>(std::lround(std::pow(std::clamp(t[k], 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f)));
        bytes.push_back(static_cast<uint8_t>(std::lround(std::clamp(t.a, 0.0f, 1.0f) * 255.0f)));
    }
    return cutout ? Texture::CreateCutoutFromPixels(std::move(bytes), from.width, from.height, 0.5f, name, true)
                  : Texture::CreateFromMemory(bytes.data(), from.width, from.height, 4, name);
}

}  // namespace

BakedSceneDrawing::BakedSceneDrawing(const BakedScene& scene, bool holdsSunAndLamps) : light_(MakeBakedLight(scene, holdsSunAndLamps)) {
    shading_ = MaterialManager::CreateMaterial(MaterialManager::GetShader("ModelShader", "assets/shaders/core/model.vert", "assets/shaders/core/model.frag"));

    std::vector<std::shared_ptr<Texture>>         maps(scene.textures.size());
    std::vector<std::shared_ptr<TextureMaterial>> looks;
    for (const BakedMaterial& m : scene.materials) {
        auto look           = std::make_shared<TextureMaterial>();
        look->BaseColor     = glm::vec4(m.albedo, 1.0f);
        look->EmissiveColor = m.glow;
        if (m.texture >= 0) {
            auto& map = maps[static_cast<size_t>(m.texture)];
            if (!map) map = ColourMap(scene.textures[static_cast<size_t>(m.texture)], m.cutout, scene.name + " " + std::to_string(m.texture));
            look->Albedo = map;
            look->Tint   = m.albedo;
            if (m.cutout) look->AlphaCutoff = 0.5f;
        }
        PutBakedLight(*look, light_);
        looks.push_back(std::move(look));
    }
    for (const BakedMesh& m : scene.meshes) {
        if (m.index.empty()) continue;
        Part part{MakeBakedMesh(scene, m), looks[static_cast<size_t>(m.material)]};
        part.radius = 0.5f * glm::distance(part.mesh->LocalBoundsMin(), part.mesh->LocalBoundsMax());
        low_        = parts_.empty() ? part.mesh->LocalBoundsMin() : glm::min(low_, part.mesh->LocalBoundsMin());
        high_       = parts_.empty() ? part.mesh->LocalBoundsMax() : glm::max(high_, part.mesh->LocalBoundsMax());
        triangles_ += m.index.size() / 3;
        parts_.push_back(std::move(part));
    }

    if (!scene.sky.texels.empty()) {
        std::vector<float> rgb;
        rgb.reserve(scene.sky.texels.size() * 3);
        for (const glm::vec4& t : scene.sky.texels) rgb.insert(rgb.end(), {t.r, t.g, t.b});
        sky_ = IBLProcessor::ProcessEquirect(rgb.data(), scene.sky.width, scene.sky.height, std::clamp(scene.sky.height / 2, 256, 2048));
    } else {
        const float black[6] = {};
        sky_                 = IBLProcessor::ProcessEquirect(black, 2, 1, 16);
    }
}

BakedSceneDrawing::~BakedSceneDrawing() {
    IBLProcessor::Cleanup(sky_);
}

void BakedSceneDrawing::Submit(SceneRenderer& renderer) const {
    for (const Part& p : parts_)
        renderer.Submit(p.mesh, shading_, Matrix4(1.0f), true, true, p.radius, p.look, p.look->EmissiveColor, 1.0f);
}

void BakedSceneDrawing::GiveSky(SceneRenderer& renderer) const {
    IBLData light;
    light.SkyColor = light.GroundColor = glm::vec3(0.0f);
    for (glm::vec3& n : light.SphericalHarmonics) n = glm::vec3(0.0f);
    light.EnvironmentCubemap     = sky_.EnvironmentCubemap;
    light.IrradianceCubemap      = sky_.IrradianceCubemap;
    light.PrefilteredCubemap     = sky_.PrefilteredCubemap;
    light.DfgLut                 = sky_.DfgLut;
    light.PrefilteredMipLevels   = sky_.PrefilteredMipLevels;
    light.EnvironmentCubemapSize = sky_.CubemapSize;
    renderer.SetEnvironmentLighting(light);
}

}  // namespace se
