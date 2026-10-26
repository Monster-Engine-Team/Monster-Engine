#include "FxSystem.h"

#include "MeshBuilder.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/resources/MeshManager.h"

namespace SwordDuel {

namespace {

glm::mat4 StretchedMatrix(const glm::vec3& pos, const glm::vec3& vel, float size, float stretch) {
    glm::vec3 y   = SafeNormalize(vel, kUp);
    glm::vec3 ref = std::abs(y.y) < 0.95f ? kUp : kFwd;
    glm::vec3 x   = glm::normalize(glm::cross(ref, y));
    glm::vec3 z   = glm::cross(x, y);
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x * size, 0.0f);
    m[1] = glm::vec4(y * size * stretch, 0.0f);
    m[2] = glm::vec4(z * size, 0.0f);
    m[3] = glm::vec4(pos, 1.0f);
    return m;
}

}  // namespace

void FxSystem::Init(se::Scene& scene, const Surfaces& surfaces) {
    auto cube = se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Cube);
    MeshBuilder disc;
    disc.Cylinder({0.0f, 0.0f, 0.0f}, 1.0f, 1.0f, 1.0f, 14);
    auto stainMesh = disc.Build();

    auto add = [&](Kind kind, int count, const SurfaceDesc& desc) {
        for (int i = 0; i < count; ++i) {
            Particle p;
            p.kind   = kind;
            p.entity = surfaces.Spawn(scene, "Fx", cube, desc, false);
            SetVisible(p.entity, false);
            particles_.push_back(p);
        }
    };
    add(Kind::Blood, 160, {{0.32f, 0.02f, 0.02f}, 0.0f, 0.35f});
    add(Kind::Spark, 90, {{1.0f, 0.75f, 0.35f}, 0.0f, 0.5f, {9.0f, 5.0f, 1.6f}});
    add(Kind::Dust, 60, {{0.42f, 0.36f, 0.29f}, 0.0f, 0.95f});

    for (int i = 0; i < 70; ++i) {
        Stain s;
        s.entity = surfaces.Spawn(scene, "Stain", stainMesh, {{0.16f, 0.015f, 0.015f}, 0.0f, 0.25f}, false);
        SetVisible(s.entity, false);
        stains_.push_back(s);
    }
}

void FxSystem::Clear() {
    for (auto& p : particles_) {
        p.alive = false;
        SetVisible(p.entity, false);
    }
    for (auto& s : stains_) {
        s.alive = false;
        SetVisible(s.entity, false);
    }
}

FxSystem::Particle* FxSystem::Acquire(Kind kind) {
    Particle* oldest = nullptr;
    for (auto& p : particles_) {
        if (p.kind != kind) continue;
        if (!p.alive) return &p;
        if (!oldest || p.life > oldest->life) oldest = &p;
    }
    return oldest;
}

void FxSystem::Blood(const glm::vec3& point, const glm::vec3& dir, int count, float force) {
    for (int i = 0; i < count; ++i) {
        Particle* p = Acquire(Kind::Blood);
        if (!p) return;
        p->alive   = true;
        p->pos     = point + rng_.InSphere() * 0.03f;
        p->vel     = (dir * rng_.Range(0.5f, 1.0f) + rng_.InSphere() * 0.55f + kUp * 0.35f) * force * rng_.Range(1.5f, 4.0f);
        p->life    = 0.0f;
        p->maxLife = rng_.Range(0.5f, 1.1f);
        p->size    = rng_.Range(0.012f, 0.03f);
        SetVisible(p->entity, true);
    }
}

void FxSystem::Sparks(const glm::vec3& point, const glm::vec3& dir, int count) {
    for (int i = 0; i < count; ++i) {
        Particle* p = Acquire(Kind::Spark);
        if (!p) return;
        p->alive   = true;
        p->pos     = point;
        p->vel     = (SafeNormalize(dir + rng_.InSphere() * 1.2f, kUp) + kUp * 0.4f) * rng_.Range(3.0f, 8.0f);
        p->life    = 0.0f;
        p->maxLife = rng_.Range(0.15f, 0.4f);
        p->size    = rng_.Range(0.006f, 0.012f);
        SetVisible(p->entity, true);
    }
}

void FxSystem::Dust(const glm::vec3& point, int count, float spread) {
    for (int i = 0; i < count; ++i) {
        Particle* p = Acquire(Kind::Dust);
        if (!p) return;
        glm::vec3 r = rng_.InSphere();
        p->alive    = true;
        p->pos      = Flatten(point) + glm::vec3(r.x, 0.0f, r.z) * spread + kUp * 0.03f;
        p->vel      = glm::vec3(r.x, 0.0f, r.z) * 0.8f + kUp * rng_.Range(0.2f, 0.5f);
        p->life     = 0.0f;
        p->maxLife  = rng_.Range(0.5f, 0.9f);
        p->size     = rng_.Range(0.04f, 0.08f);
        SetVisible(p->entity, true);
    }
}

void FxSystem::AddStain(const glm::vec3& pos, float size) {
    Stain& s = stains_[nextStain_];
    nextStain_ = (nextStain_ + 1) % stains_.size();
    s.alive = true;
    s.pos   = Flatten(pos);
    s.size  = size;
    s.grow  = 0.0f;
    s.yaw   = rng_.Range(0.0f, kTwoPi);
    SetVisible(s.entity, true);
}

void FxSystem::Update(float dt) {
    const glm::vec3 g(0.0f, -9.81f, 0.0f);
    for (auto& p : particles_) {
        if (!p.alive) continue;
        p.life += dt;
        if (p.life >= p.maxLife) {
            p.alive = false;
            SetVisible(p.entity, false);
            continue;
        }
        switch (p.kind) {
            case Kind::Blood:
                p.vel += g * dt;
                p.pos += p.vel * dt;
                if (p.pos.y <= 0.005f) {
                    if (rng_.Chance(0.3f)) AddStain(p.pos, rng_.Range(0.03f, 0.09f));
                    p.alive = false;
                    SetVisible(p.entity, false);
                }
                break;
            case Kind::Spark:
                p.vel += g * 0.6f * dt;
                p.vel *= std::exp(-2.5f * dt);
                p.pos += p.vel * dt;
                if (p.pos.y < 0.01f) {
                    p.pos.y = 0.01f;
                    p.vel.y = -p.vel.y * 0.35f;
                }
                break;
            case Kind::Dust:
                p.vel *= std::exp(-3.0f * dt);
                p.pos += p.vel * dt;
                break;
        }
    }
    for (auto& s : stains_) {
        if (s.alive) s.grow = std::min(1.0f, s.grow + dt * 4.0f);
    }
}

void FxSystem::Sync() {
    for (auto& p : particles_) {
        if (!p.alive) continue;
        float     fade = 1.0f - p.life / p.maxLife;
        glm::mat4 m(1.0f);
        switch (p.kind) {
            case Kind::Blood: m = StretchedMatrix(p.pos, p.vel, p.size, 1.0f + glm::length(p.vel) * 0.25f); break;
            case Kind::Spark: m = StretchedMatrix(p.pos, p.vel, p.size * (0.4f + 0.6f * fade), 2.0f + glm::length(p.vel) * 1.6f); break;
            case Kind::Dust: {
                float size = p.size * (1.0f + 2.5f * (1.0f - fade)) * fade;
                m          = StretchedMatrix(p.pos, kUp, size, 1.0f);
                break;
            }
        }
        SetWorldMatrix(p.entity, m);
    }
    for (auto& s : stains_) {
        if (!s.alive) continue;
        float     r = s.size * (0.4f + 0.6f * ApplyEase(Ease::OutCubic, s.grow));
        glm::mat4 m = glm::toMat4(YawRotation(s.yaw));
        m[0] *= r;
        m[1] *= 0.002f;
        m[2] *= r * 0.8f;
        m[3] = glm::vec4(s.pos + kUp * 0.003f, 1.0f);
        SetWorldMatrix(s.entity, m);
    }
}

}  // namespace SwordDuel
