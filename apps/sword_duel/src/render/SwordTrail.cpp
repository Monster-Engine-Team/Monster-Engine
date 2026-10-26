#include "SwordTrail.h"

#include <vector>

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/VertexArray.h"

namespace SwordDuel {

namespace {
constexpr int kFloatsPerVertex = 8;
}

void SwordTrail::Init(se::Scene& scene, const Surfaces& surfaces, const SurfaceDesc& look) {
    const uint32_t vertexCount = kMaxSamples * 2;
    vertices_ = std::make_shared<se::VertexBuffer>(vertexCount * kFloatsPerVertex * sizeof(float));
    vertices_->SetLayout(se::BufferLayout({{se::ShaderDataType::Float3, "a_Position"},
                                           {se::ShaderDataType::Float3, "a_Normal"},
                                           {se::ShaderDataType::Float2, "a_TexCoord"}}));
    // One-sided strip; Sync() orders each sample's vertex pair so the strip faces the camera.
    std::vector<uint32_t> indices;
    for (uint32_t i = 0; i + 1 < kMaxSamples; ++i) {
        uint32_t a = i * 2, b = a + 1, c = a + 2, d = a + 3;
        indices.insert(indices.end(), {a, c, b, b, c, d});
    }
    auto ib = std::make_shared<se::IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size()));
    mesh_   = std::make_shared<se::VertexArray>();
    mesh_->AddVertexBuffer(vertices_);
    mesh_->SetIndexBuffer(ib);
    entity_ = surfaces.Spawn(scene, "SwordTrail", mesh_, look, false);
    SetVisible(entity_, false);
}

void SwordTrail::Clear() {
    samples_.clear();
    wasEmitting_ = false;
    SetVisible(entity_, false);
}

void SwordTrail::Update(float dt, const glm::vec3& base, const glm::vec3& tip, bool emit) {
    for (auto& s : samples_) s.age += dt;
    while (!samples_.empty() && samples_.back().age > kLifetime) samples_.pop_back();

    // The ribbon covers the outer half of the blade, where the motion is fastest.
    glm::vec3 inner = glm::mix(base, tip, 0.3f);
    if (emit) {
        if (wasEmitting_ && !samples_.empty()) {
            // Fill the gap since last frame with a smooth arc.
            glm::vec3 p0b = samples_.size() > 1 ? samples_[1].base : lastBase_;
            glm::vec3 p0t = samples_.size() > 1 ? samples_[1].tip : lastTip_;
            for (int k = 1; k <= 2; ++k) {
                float t = k / 3.0f;
                samples_.push_front({CatmullRom(p0b, lastBase_, inner, inner, t),
                                     CatmullRom(p0t, lastTip_, tip, tip, t), dt * (1.0f - t)});
            }
        }
        samples_.push_front({inner, tip, 0.0f});
        lastBase_ = inner;
        lastTip_  = tip;
    }
    wasEmitting_ = emit;
    while (samples_.size() > kMaxSamples) samples_.pop_back();
}

void SwordTrail::Sync(const glm::vec3& cameraPos) {
    if (samples_.size() < 2) {
        SetVisible(entity_, false);
        return;
    }
    // Which way the strip winds: compare the newest quad's normal with the view direction.
    const Sample& s0    = samples_[0];
    const Sample& s1    = samples_[1];
    glm::vec3     n     = glm::cross(s1.base - s0.base, s0.tip - s0.base);
    bool          flip  = glm::dot(n, cameraPos - s0.tip) < 0.0f;
    glm::vec3     toCam = SafeNormalize(cameraPos - s0.tip, kUp);

    std::vector<float> data(kMaxSamples * 2 * kFloatsPerVertex, 0.0f);
    auto put = [&](int vertex, const glm::vec3& p, float u, float v) {
        float* d = &data[vertex * kFloatsPerVertex];
        d[0] = p.x, d[1] = p.y, d[2] = p.z;
        d[3] = toCam.x, d[4] = toCam.y, d[5] = toCam.z;
        d[6] = u, d[7] = v;
    };
    for (int i = 0; i < kMaxSamples; ++i) {
        const Sample& s    = samples_[std::min<size_t>(i, samples_.size() - 1)];
        float         fade = 1.0f - Clamp01(s.age / kLifetime);
        glm::vec3     edge = glm::mix(s.tip, s.base, fade);  // narrows to the tip as it ages
        float         u    = float(i) / kMaxSamples;
        put(i * 2 + (flip ? 1 : 0), edge, u, 0.0f);
        put(i * 2 + (flip ? 0 : 1), s.tip, u, 1.0f);
    }
    vertices_->SetData(data.data(), static_cast<uint32_t>(data.size() * sizeof(float)));
    SetVisible(entity_, true);
    SetWorldMatrix(entity_, glm::mat4(1.0f));
}

}  // namespace SwordDuel
