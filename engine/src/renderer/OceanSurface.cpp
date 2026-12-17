#include "engine/renderer/OceanSurface.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "engine/Shader.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

constexpr int kFloorUnit = 32;  // (0..31 are the fragment shader's; this one only the vertex shader reads)

std::shared_ptr<VertexArray> Upload(const std::vector<float>& v, const std::vector<uint32_t>& i, const glm::vec3& lo, const glm::vec3& hi) {
    auto vb = std::make_shared<VertexBuffer>(v.data(), static_cast<uint32_t>(v.size() * sizeof(float)));
    vb->SetLayout(BufferLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}, {ShaderDataType::Float2, "a_TexCoord"}}));
    auto ib = std::make_shared<IndexBuffer>(i.data(), static_cast<uint32_t>(i.size()));
    auto va = std::make_shared<VertexArray>();
    va->AddVertexBuffer(vb);
    va->SetIndexBuffer(ib);
    va->SetLocalBounds(lo, hi);
    return va;
}

}  // namespace

std::shared_ptr<OceanSurface> OceanSurface::Create(const OceanWaves& waves, float spacing, float reach, int cells) {
    std::shared_ptr<OceanSurface> s(new OceanSurface());
    s->waves_ = waves;
    s->near_  = std::max(spacing, 0.01f);
    cells     = std::max(16, cells & ~1);
    const int half = cells / 2;
    // The first `flat` steps out from the eye `spacing` apart; then each a little longer than the one
    // before, by the ratio that reaches `reach` at the edge.
    const int flat   = std::min(half / 4, 24);
    auto      extent = [&](float r) {
        float e = static_cast<float>(flat) * s->near_, step = s->near_;
        for (int j = 0; j < half - flat; ++j) step *= r, e += step;
        return e;
    };
    float r = 1.0f;
    if (extent(1.0f) < reach) {
        float lo = 1.0f, hi = 2.0f;
        for (int it = 0; it < 60; ++it) (extent(0.5f * (lo + hi)) < reach ? lo : hi) = 0.5f * (lo + hi);
        r = 0.5f * (lo + hi);
    }
    std::vector<float> off(static_cast<size_t>(cells + 1), 0.0f), gap(static_cast<size_t>(cells + 1), s->near_);
    float e = 0.0f, step = s->near_;
    for (int c = 0; c < half; ++c) {
        if (c >= flat) step *= r;
        e += c < flat ? s->near_ : step;
        off[static_cast<size_t>(half + 1 + c)] = e, off[static_cast<size_t>(half - 1 - c)] = -e;
    }
    for (int i = 0; i <= cells; ++i) {
        const float a = i > 0 ? off[static_cast<size_t>(i)] - off[static_cast<size_t>(i - 1)] : 0.0f;
        const float b = i < cells ? off[static_cast<size_t>(i + 1)] - off[static_cast<size_t>(i)] : 0.0f;
        gap[static_cast<size_t>(i)] = std::max(a, b);
    }
    const float reachY = waves.Reach() + 1.0f, side = e * 1.02f + waves.chop * waves.Reach();
    for (int face = 0; face < 2; ++face) {
        std::vector<float>    v;
        std::vector<uint32_t> idx;
        v.reserve(static_cast<size_t>((cells + 1) * (cells + 1) * 8));
        const float ny = face == 0 ? 1.0f : -1.0f;
        for (int j = 0; j <= cells; ++j)
            for (int i = 0; i <= cells; ++i) {
                const float g = std::max(gap[static_cast<size_t>(i)], gap[static_cast<size_t>(j)]);
                v.insert(v.end(), {off[static_cast<size_t>(i)], 0.0f, off[static_cast<size_t>(j)], 0.0f, ny, 0.0f, g, 0.0f});
            }
        idx.reserve(static_cast<size_t>(cells * cells * 6));
        for (int j = 0; j < cells; ++j)
            for (int i = 0; i < cells; ++i) {
                const uint32_t a = static_cast<uint32_t>(j * (cells + 1) + i), b = a + 1, c = a + static_cast<uint32_t>(cells + 1), d = c + 1;
                if (face == 0) idx.insert(idx.end(), {a, c, b, b, c, d});
                else idx.insert(idx.end(), {a, b, c, b, d, c});
            }
        (face == 0 ? s->top_ : s->under_) = Upload(v, idx, glm::vec3(-side, -reachY, -side), glm::vec3(side, reachY, side));
    }
    s->points_ = (cells + 1) * (cells + 1);
    s->UploadFloor();
    s->UploadShore();
    return s;
}

OceanSurface::~OceanSurface() {
    if (floorTex_) glDeleteTextures(1, &floorTex_);
    if (shoreTex_) glDeleteTextures(1, &shoreTex_);
}

void OceanSurface::SetWaves(const OceanWaves& waves) {
    const bool floorChanged = waves.floor.heights != waves_.floor.heights;
    waves_ = waves;
    if (floorChanged) UploadFloor();
    if (waves_.shore.get() != shoreUp_) UploadShore();
}

void OceanSurface::UploadShore() {
    shoreUp_ = waves_.shore.get();
    if (shoreTex_) glDeleteTextures(1, &shoreTex_), shoreTex_ = 0;
    const size_t plane = static_cast<size_t>(shoreUp_ ? shoreUp_->columns * shoreUp_->rows : 0);
    if (!shoreUp_ || plane == 0 || shoreUp_->texels.size() < plane) return;
    // One layer per wave and one for all of them, each a grid of the shore's points: the sampler
    // blends the four round a point (one read per wave, where the shader did the four itself).
    // Then one more: 1 where every wave is as on the deep sea (no lag, its own height and wave
    // vector, no set-up, nothing breaking, the depth too great to stretch its orbit), else 0. Where
    // the four round a point are all 1 the shader reads no wave's layer.
    const int layers = static_cast<int>(shoreUp_->texels.size() / plane);
    std::vector<glm::vec4> texels(shoreUp_->texels);
    texels.resize(texels.size() + plane, glm::vec4(0.0f));
    OceanWaves::Derived d[OceanWaves::kMaxWaves];
    int                 n = 0;
    waves_.Derive(d, n);
    constexpr float kThin = 0.12f, kOrbitMost = 2.5f;  // (OceanWaves.cpp's)
    constexpr float kSame = 1e-3f;                      // off the deep sea's by less than this: the same
    const int       all   = shoreUp_->waves;
    const float     chop = waves_.chop, most = std::max(chop, kOrbitMost);
    size_t          deep = 0;
    for (size_t t = 0; t < plane && all == n; ++t) {
        const glm::vec4 a = shoreUp_->texels[static_cast<size_t>(all) * plane + t];
        bool same = std::abs(a.x) < kSame && std::abs(a.y) < kSame;
        for (int w = 0; w < n && same; ++w) {
            const glm::vec4 s  = shoreUp_->texels[static_cast<size_t>(w) * plane + t];
            const glm::vec2 k  = d[w].dir * d[w].k;
            const float     kl = std::max(glm::length(glm::vec2(s.z, s.w)), 1e-5f);
            const float     orbit = std::min(chop / std::tanh(std::max(kl * std::max(a.z, kThin), 1e-3f)), most);
            same = std::abs(s.x) < kSame && std::abs(s.y - 1.0f) < kSame && glm::length(glm::vec2(s.z, s.w) - k) < kSame * d[w].k &&
                   std::abs(orbit - chop) < kSame * std::max(chop, 1e-3f);
        }
        texels[static_cast<size_t>(layers) * plane + t] = glm::vec4(same ? 1.0f : 0.0f);
        deep += same;
    }
    deepShare_ = static_cast<float>(deep) / static_cast<float>(plane);
    glGenTextures(1, &shoreTex_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, shoreTex_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA32F, shoreUp_->columns, shoreUp_->rows, layers + 1, 0, GL_RGBA, GL_FLOAT, texels.data());
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
}

void OceanSurface::UploadFloor() {
    if (floorTex_) glDeleteTextures(1, &floorTex_), floorTex_ = 0;
    const OceanFloor& f = waves_.floor;
    if (f.Empty() || f.heights->size() < static_cast<size_t>(f.columns * f.rows)) return;
    glGenTextures(1, &floorTex_);
    glBindTexture(GL_TEXTURE_2D, floorTex_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, f.columns, f.rows, 0, GL_RED, GL_FLOAT, f.heights->data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

glm::mat4 OceanSurface::Transform(const glm::vec3& eye) const {
    glm::mat4 m(1.0f);
    m[3] = glm::vec4(std::floor(eye.x / near_) * near_, waves_.level, std::floor(eye.z / near_) * near_, 1.0f);
    return m;
}

void OceanSurface::Apply(Shader& shader) const {
    OceanWaves::Derived d[OceanWaves::kMaxWaves];
    int                 n = 0;
    waves_.Derive(d, n);
    glm::vec4 A[OceanWaves::kMaxWaves]{}, B[OceanWaves::kMaxWaves]{};
    float     sum = 0.0f;
    for (int i = 0; i < n; ++i) {
        A[i] = glm::vec4(d[i].dir, d[i].k, d[i].amp);
        B[i] = glm::vec4(d[i].omega, d[i].phase, 0.0f, 0.0f);
        sum += std::abs(d[i].amp);
    }
    shader.setInt("uWaveCount", n);
    shader.setVec4Array("uWaveA", A, OceanWaves::kMaxWaves);
    shader.setVec4Array("uWaveB", B, OceanWaves::kMaxWaves);
    shader.setVec4("uWaveShape", glm::vec4(waves_.level, waves_.chop, waves_.foamFold, sum));
    shader.setVec4("uWaveBounds", glm::vec4(waves_.min.x, waves_.min.y, waves_.max.x, waves_.max.y));
    shader.setInt("uWaveFloor", kFloorUnit);
    shader.setInt("uWaveFloorOn", floorTex_ ? 1 : 0);
    const OceanShore* sh = waves_.shore.get();
    const bool shoreOn = shoreTex_ && sh && sh->waves == n;
    shader.setInt("uWaveShoreOn", shoreOn ? 1 : 0);
    shader.setInt("uWaveShoreTex", kShoreUnit);
    if (shoreOn) {
        shader.setVec4("uWaveShoreRect", glm::vec4(sh->corner, 1.0f / sh->spacing, static_cast<float>(sh->waves)));
        shader.setVec4("uWaveShoreSize", glm::vec4(static_cast<float>(sh->columns), static_cast<float>(sh->rows), 0.0f, 0.0f));
        glActiveTexture(GL_TEXTURE0 + kShoreUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY, shoreTex_);
        glActiveTexture(GL_TEXTURE0);
    }
    if (floorTex_) {
        shader.setVec4("uWaveFloorRect", glm::vec4(waves_.floor.corner, waves_.floor.spacing, 0.0f));
        glActiveTexture(GL_TEXTURE0 + kFloorUnit);
        glBindTexture(GL_TEXTURE_2D, floorTex_);
        glActiveTexture(GL_TEXTURE0);
    }
}

void OceanSurface::Off(Shader& shader) {
    shader.setInt("uWaveCount", 0);
    shader.setInt("uWaveFloorOn", 0);
    shader.setInt("uWaveShoreOn", 0);
    shader.setInt("uWaveShoreTex", kShoreUnit);
    shader.setInt("uWaveFloor", kFloorUnit);
}

}  // namespace se
