#include "Arena.h"

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/resources/MeshManager.h"

namespace SwordDuel {

namespace {
constexpr int kCube     = static_cast<int>(se::PrimitiveMeshType::Cube);
constexpr int kCylinder = static_cast<int>(se::PrimitiveMeshType::Cylinder);
constexpr int kSphere   = static_cast<int>(se::PrimitiveMeshType::Sphere);

const SurfaceDesc kEarth{{0.23f, 0.19f, 0.14f}, 0.0f, 0.95f};
const SurfaceDesc kStone{{0.42f, 0.40f, 0.37f}, 0.0f, 0.85f};
const SurfaceDesc kStoneDark{{0.30f, 0.29f, 0.27f}, 0.0f, 0.9f};
const SurfaceDesc kIron{{0.12f, 0.11f, 0.10f}, 0.7f, 0.5f};
const SurfaceDesc kWood{{0.28f, 0.18f, 0.10f}, 0.0f, 0.8f};
}  // namespace

se::Entity Arena::Static(se::Scene& scene, const Surfaces& surfaces, const char* name, int primitive,
                         const glm::vec3& pos, const glm::vec3& scale, float yawDeg, const SurfaceDesc& desc,
                         bool shadows) {
    auto       mesh   = se::MeshManager::GetPrimitive(static_cast<se::PrimitiveMeshType>(primitive));
    se::Entity entity = surfaces.Spawn(scene, name, mesh, desc, shadows);
    auto&      t      = entity.GetComponent<se::TransformComponent>();
    t.SetPosition(pos);
    t.SetScale(scale);
    t.SetRotation({0.0f, yawDeg, 0.0f});
    return entity;
}

void Arena::Brazier(se::Scene& scene, const Surfaces& surfaces, const glm::vec3& pos) {
    Static(scene, surfaces, "BrazierLeg", kCylinder, pos + kUp * 0.45f, {0.12f, 0.9f, 0.12f}, 0.0f, kIron);
    Static(scene, surfaces, "BrazierBowl", kCylinder, pos + kUp * 0.95f, {0.62f, 0.18f, 0.62f}, 0.0f, kIron);
    Static(scene, surfaces, "BrazierCoals", kCylinder, pos + kUp * 1.03f, {0.52f, 0.05f, 0.52f}, 0.0f,
           {{0.15f, 0.04f, 0.02f}, 0.0f, 0.9f, {2.2f, 0.5f, 0.1f}}, false);
    auto cube = se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Cube);
    for (int i = 0; i < 5; ++i) {
        Flame f;
        f.base   = pos + kUp * 1.05f + glm::vec3(rng_.Range(-0.14f, 0.14f), 0.0f, rng_.Range(-0.14f, 0.14f));
        f.seed   = rng_.Range(0.0f, 100.0f);
        f.size   = rng_.Range(0.14f, 0.24f);
        f.entity = surfaces.Spawn(scene, "Flame", cube, {{1.0f, 0.55f, 0.15f}, 0.0f, 1.0f, {7.0f, 2.6f, 0.5f}}, false);
        flames_.push_back(f);
    }
}

void Arena::Build(se::Scene& scene, const Surfaces& surfaces) {
    // Ground and the flagstone duel circle.
    Static(scene, surfaces, "Ground", kCube, {0.0f, -0.5f, 0.0f}, {90.0f, 1.0f, 90.0f}, 0.0f, kEarth);
    Static(scene, surfaces, "Circle", kCylinder, {0.0f, -0.04f, 0.0f}, {26.0f, 0.1f, 26.0f}, 0.0f, kStone);
    Static(scene, surfaces, "CircleRim", kCylinder, {0.0f, -0.045f, 0.0f}, {27.4f, 0.1f, 27.4f}, 0.0f, kStoneDark);
    for (int i = 0; i < 34; ++i) {
        float     a = rng_.Range(0.0f, kTwoPi), r = rng_.Range(1.5f, 12.5f);
        glm::vec3 p(std::cos(a) * r, 0.0f, std::sin(a) * r);
        float     shade = rng_.Range(0.30f, 0.38f);
        Static(scene, surfaces, "Flagstone", kCube, p, {rng_.Range(0.7f, 1.2f), 0.06f, rng_.Range(0.6f, 1.0f)},
               rng_.Range(0.0f, 180.0f), {{shade, shade * 0.95f, shade * 0.88f}, 0.0f, 0.9f}, false);
    }

    // Ring of broken pillars.
    const int pillars = 12;
    for (int i = 0; i < pillars; ++i) {
        float     a      = kTwoPi * i / pillars + 0.13f;
        glm::vec3 p(std::cos(a) * 14.0f, 0.0f, std::sin(a) * 14.0f);
        float     height = (i % 3 == 1) ? rng_.Range(1.2f, 2.4f) : rng_.Range(4.0f, 5.5f);
        Static(scene, surfaces, "PillarBase", kCube, p + kUp * 0.25f, {1.3f, 0.5f, 1.3f}, Degrees(a), kStoneDark);
        Static(scene, surfaces, "Pillar", kCylinder, p + kUp * (0.5f + height * 0.5f), {0.9f, height, 0.9f}, 0.0f, kStone);
        if (height > 3.0f) {
            Static(scene, surfaces, "Capital", kCube, p + kUp * (0.5f + height + 0.18f), {1.25f, 0.36f, 1.25f},
                   Degrees(a), kStoneDark);
        } else {
            glm::vec3 fall = glm::normalize(glm::vec3(std::cos(a + 0.8f), 0.0f, std::sin(a + 0.8f)));
            Static(scene, surfaces, "FallenDrum", kCylinder, p + fall * 1.6f + kUp * 0.42f, {0.85f, 0.9f, 0.85f},
                   rng_.Range(0.0f, 90.0f), kStone);
        }
    }

    // Low ruined wall segments around the courtyard.
    const int segments = 18;
    for (int i = 0; i < segments; ++i) {
        if (i % 6 == 2) continue;  // gaps
        float     a = kTwoPi * (i + 0.5f) / segments;
        glm::vec3 p(std::cos(a) * WallRadius(), 0.0f, std::sin(a) * WallRadius());
        float     h = rng_.Range(0.8f, 2.2f);
        Static(scene, surfaces, "Wall", kCube, p + kUp * (h * 0.5f), {5.4f, h, 0.8f}, -Degrees(a) + 90.0f, kStoneDark);
    }

    // Braziers framing the circle.
    for (int i = 0; i < 4; ++i) {
        float a = kTwoPi * i / 4.0f + kPi * 0.25f;
        Brazier(scene, surfaces, {std::cos(a) * 12.4f, 0.0f, std::sin(a) * 12.4f});
    }

    // Clutter: crates, barrels and rubble near the walls.
    for (int i = 0; i < 10; ++i) {
        float     a = rng_.Range(0.0f, kTwoPi), r = rng_.Range(13.0f, 15.5f);
        glm::vec3 p(std::cos(a) * r, 0.0f, std::sin(a) * r);
        if (i % 2 == 0) {
            float s = rng_.Range(0.6f, 0.9f);
            Static(scene, surfaces, "Crate", kCube, p + kUp * (s * 0.5f), glm::vec3(s), rng_.Range(0.0f, 90.0f), kWood);
        } else {
            Static(scene, surfaces, "Barrel", kCylinder, p + kUp * 0.5f, {0.6f, 1.0f, 0.6f}, 0.0f, kWood);
        }
    }
    for (int i = 0; i < 24; ++i) {
        float     a = rng_.Range(0.0f, kTwoPi), r = rng_.Range(12.0f, 17.0f);
        float     s = rng_.Range(0.15f, 0.5f);
        glm::vec3 p(std::cos(a) * r, s * 0.3f, std::sin(a) * r);
        Static(scene, surfaces, "Rubble", kSphere, p, {s, s * 0.7f, s * 1.2f}, rng_.Range(0.0f, 180.0f), kStoneDark);
    }
}

void Arena::Update(float dt) { time_ += dt; }

void Arena::Sync() {
    for (const auto& f : flames_) {
        float     flicker = 0.75f + 0.25f * WobbleNoise(time_ * 9.0f, f.seed);
        float     h       = f.size * (1.4f + 0.6f * WobbleNoise(time_ * 6.0f, f.seed + 3.0f)) * flicker;
        glm::vec3 sway(0.03f * WobbleNoise(time_ * 4.0f, f.seed + 1.0f), 0.0f,
                       0.03f * WobbleNoise(time_ * 4.4f, f.seed + 2.0f));
        glm::mat4 m = glm::toMat4(YawRotation(time_ * 1.7f + f.seed));
        m[0] *= f.size * 0.55f * flicker;
        m[1] *= h;
        m[2] *= f.size * 0.55f * flicker;
        m[3] = glm::vec4(f.base + sway + kUp * (h * 0.4f), 1.0f);
        SetWorldMatrix(f.entity, m);
    }
}

}  // namespace SwordDuel
