#include "Checks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

#include "OffScreen.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/SkyLight.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/MaterialManager.h"

namespace sample {
namespace {

using glm::vec2;
using glm::vec3;
using glm::vec4;

std::shared_ptr<se::Material> ModelMaterial() {
    const std::filesystem::path core = "assets/shaders/core";
    return se::MaterialManager::CreateMaterial(se::MaterialManager::GetShader("ModelShader", core / "model.vert", core / "model.frag"));
}

// As model.vert reads it.
struct OldVertex {
    vec3 at, normal;
    vec2 uv;
    vec3 tangent, bitangent;
    vec2 light;
};

// A square of `cells` by `cells`, its corner at `corner`, its sides `across` and `up`, facing across x up; the
// map's rectangle from `lo` to `hi`.
void AddSquare(std::vector<OldVertex>& vertices, std::vector<uint32_t>& indices, vec3 corner, vec3 across, vec3 up, int cells, vec2 lo, vec2 hi) {
    const uint32_t first = static_cast<uint32_t>(vertices.size()), row = static_cast<uint32_t>(cells) + 1;
    const vec3     t = glm::normalize(across), b = glm::normalize(up), n = glm::normalize(glm::cross(across, up));
    for (int y = 0; y <= cells; ++y)
        for (int x = 0; x <= cells; ++x) {
            const vec2 at = vec2(x, y) / static_cast<float>(cells);
            vertices.push_back({corner + across * at.x + up * at.y, n, at * 4.0f, t, b, glm::mix(lo, hi, at)});
        }
    for (uint32_t y = 0; y < static_cast<uint32_t>(cells); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(cells); ++x) {
            const uint32_t a = first + y * row + x;
            for (const uint32_t i : {a, a + 1, a + row + 1, a, a + row + 1, a + row}) indices.push_back(i);
        }
}

std::shared_ptr<se::VertexArray> OldMesh(const std::vector<OldVertex>& vertices, const std::vector<uint32_t>& indices) {
    auto mesh   = std::make_shared<se::VertexArray>();
    auto buffer = std::make_shared<se::VertexBuffer>(vertices.data(), static_cast<uint32_t>(vertices.size() * sizeof(OldVertex)));
    buffer->SetLayout({{se::ShaderDataType::Float3, "a_Position"}, {se::ShaderDataType::Float3, "a_Normal"}, {se::ShaderDataType::Float2, "a_TexCoord"},
                       {se::ShaderDataType::Float3, "a_Tangent"}, {se::ShaderDataType::Float3, "a_Bitangent"}, {se::ShaderDataType::Float2, "a_LightUV"}});
    mesh->AddVertexBuffer(buffer);
    mesh->SetIndexBuffer(std::make_shared<se::IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size())));
    return mesh;
}

std::vector<Picture> DrawOldLightmap(se::SceneRenderer& renderer) {
    std::vector<OldVertex> floor, box;
    std::vector<uint32_t>  floorIndices, boxIndices;
    AddSquare(floor, floorIndices, {-3.0f, 0.0f, 3.0f}, {6.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -6.0f}, 8, vec2(0.02f), vec2(0.98f, 0.48f));
    AddSquare(box, boxIndices, {-0.8f, 0.0f, 0.8f}, {1.6f, 0.0f, 0.0f}, {0.0f, 1.6f, 0.0f}, 4, vec2(0.02f, 0.52f), vec2(0.32f, 0.98f));
    AddSquare(box, boxIndices, {0.8f, 0.0f, 0.8f}, {0.0f, 0.0f, -1.6f}, {0.0f, 1.6f, 0.0f}, 4, vec2(0.35f, 0.52f), vec2(0.65f, 0.98f));
    AddSquare(box, boxIndices, {-0.8f, 1.6f, 0.8f}, {1.6f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.6f}, 4, vec2(-1.0f), vec2(-1.0f));  // (no light of its own)

    constexpr int      kSize = 64;
    std::vector<float> light;
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x)
            for (int k = 0; k < 3; ++k) light.push_back(1.5f + std::sin(0.35f * static_cast<float>(x + 7 * k)) * std::cos(0.23f * static_cast<float>(y - 5 * k)));
    const uint32_t map = se::SceneRenderer::CreateLightmapTexture(light.data(), kSize, kSize);

    std::vector<uint8_t> bumps, tiles;
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const vec3 n = glm::normalize(vec3(0.5f * std::sin(0.4f * static_cast<float>(x)), 0.5f * std::cos(0.3f * static_cast<float>(y)), 1.0f));
            for (int k = 0; k < 3; ++k) {
                bumps.push_back(static_cast<uint8_t>((n[k] * 0.5f + 0.5f) * 255.0f + 0.5f));
                tiles.push_back(static_cast<uint8_t>(90 + 40 * k + 60 * ((x / 8 + y / 8) % 2)));
            }
        }

    auto floorLook = std::make_shared<se::TextureMaterial>(), boxLook = std::make_shared<se::TextureMaterial>();
    floorLook->Albedo          = se::Texture::CreateFromMemory(tiles.data(), kSize, kSize, 3, "old lightmap tiles");
    floorLook->RoughnessFactor = 0.3f;
    floorLook->Lightmap        = map;
    boxLook->Normal            = se::Texture::CreateFromMemory(bumps.data(), kSize, kSize, 3, "old lightmap bumps");
    boxLook->BaseColor         = vec4(0.7f, 0.4f, 0.3f, 1.0f);
    boxLook->Lightmap          = map;

    se::ClearDay day;
    renderer.SetEnvironmentLighting(se::MakeSkyIbl(day));
    se::SceneRenderer::DirectionalLightData sun;
    sun.Direction = -glm::normalize(day.ToSun);
    sun.Color     = vec3(1.0f, 0.95f, 0.85f);
    sun.Intensity = 2.0f;
    renderer.SetDirectionalLight(sun);
    se::SceneRenderer::PointLightData lamp;
    lamp.Position  = vec3(1.8f, 1.2f, 1.8f);
    lamp.Range     = 5.0f;
    lamp.Color     = vec3(1.0f, 0.6f, 0.3f);
    lamp.Intensity = 3.0f;
    renderer.SetPointLights({lamp});
    renderer.SetSSAOEnabled(true);
    renderer.SetScreenReflections(true);
    renderer.SetScreenBounce(2.0f);

    const auto material = ModelMaterial();
    Camera     camera(vec3(2.6f, 2.0f, 3.4f));
    camera.SetYaw(-128.0f), camera.SetPitch(-22.0f);

    std::vector<Picture> pictures;
    const bool           clusters = se::AutoClusters::Enabled();
    for (const bool on : {false, true}) {
        se::AutoClusters::SetEnabled(on);
        const auto floorMesh = OldMesh(floor, floorIndices), boxMesh = OldMesh(box, boxIndices);
        const auto submit = [&] {
            renderer.Submit(floorMesh, material, glm::mat4(1.0f), true, true, 5.0f, floorLook);
            renderer.Submit(boxMesh, material, glm::mat4(1.0f), true, true, 2.0f, boxLook);
        };
        if (on) DrawOffScreen(renderer, camera, 320, 180, 1, submit), renderer.AutoClustering().Finish(renderer.Clusters());
        pictures.push_back(DrawOffScreen(renderer, camera, 320, 180, 6, submit));
    }
    se::AutoClusters::SetEnabled(clusters);
    renderer.ClearDirectionalLight();
    renderer.SetPointLights({});
    renderer.SetEnvironmentLighting({});
    renderer.SetScreenBounce(0.0f);
    renderer.SetScreenReflections(false);
    renderer.SetSSAOEnabled(false);
    se::SceneRenderer::DeleteTexture(map);
    return pictures;
}

}  // namespace

int CheckOldLightmap(se::SceneRenderer& renderer, const std::string& path) {
    const std::vector<Picture> pictures = DrawOldLightmap(renderer);
    std::vector<vec3>          now;
    for (const Picture& p : pictures) now.insert(now.end(), p.pixels.begin(), p.pixels.end());
    if (!std::filesystem::exists(path)) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(now.data()), static_cast<std::streamsize>(now.size() * sizeof(vec3)));
        std::printf("old lightmap: %zu pixels written to %s\n", now.size(), path.c_str());
        return 0;
    }
    std::vector<vec3> then(now.size());
    std::ifstream(path, std::ios::binary).read(reinterpret_cast<char*>(then.data()), static_cast<std::streamsize>(then.size() * sizeof(vec3)));
    size_t differ = 0;
    float  most   = 0.0f;
    for (size_t i = 0; i < now.size(); ++i) {
        const vec3 d = glm::abs(now[i] - then[i]);
        differ += now[i] != then[i], most = std::max(most, std::max(d.x, std::max(d.y, d.z)));
    }
    std::printf("%s  old lightmap: %zu of %zu pixels differ from %s, by at most %g\n", differ ? "FAIL" : "ok  ", differ, now.size(), path.c_str(), most);
    return differ ? 1 : 0;
}

}  // namespace sample
