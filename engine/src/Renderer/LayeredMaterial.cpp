#include "engine/renderer/LayeredMaterial.h"

#include <glad/glad.h>
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <future>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/core/LoadProfile.h"

namespace se {

namespace {

// One picture brought to size x size, RGBA8, rows from the bottom (as GL reads them).
struct Picture {
    std::vector<uint8_t> rgba;
    bool                 found = false;
    std::string          why;
};

// Area-average resampling (each texel the mean of the source texels it covers); nearest when
// growing. Enough for bringing 2k and 4k maps down to the array's size.
std::vector<uint8_t> Resample(const uint8_t* src, int w, int h, int size) {
    std::vector<uint8_t> out(static_cast<size_t>(size) * size * 4u);
    const double         sx = static_cast<double>(w) / size, sy = static_cast<double>(h) / size;
    for (int y = 0; y < size; ++y) {
        const int y0 = static_cast<int>(y * sy), y1 = std::max(y0 + 1, static_cast<int>((y + 1) * sy));
        for (int x = 0; x < size; ++x) {
            const int x0 = static_cast<int>(x * sx), x1 = std::max(x0 + 1, static_cast<int>((x + 1) * sx));
            uint32_t  sum[4] = {0, 0, 0, 0};
            for (int j = y0; j < std::min(y1, h); ++j)
                for (int i = x0; i < std::min(x1, w); ++i)
                    for (int c = 0; c < 4; ++c) sum[c] += src[(static_cast<size_t>(j) * w + i) * 4u + c];
            const uint32_t n = static_cast<uint32_t>((std::min(y1, h) - y0) * (std::min(x1, w) - x0));
            for (int c = 0; c < 4; ++c) out[(static_cast<size_t>(y) * size + x) * 4u + c] = static_cast<uint8_t>((sum[c] + n / 2) / std::max(n, 1u));
        }
    }
    return out;
}

Picture Read(const std::string& path, int size) {
    Picture p;
    if (path.empty()) return p;
    if (!std::filesystem::exists(path)) {
        p.why = "not there: " + path;
        return p;
    }
    SE_LOAD_SCOPE("layered material: one image (threads)");
    int      w = 0, h = 0, n = 0;
    uint8_t* data = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!data) {
        p.why = "could not be read: " + path;
        return p;
    }
    p.rgba  =(w == size && h == size) ? std::vector<uint8_t>(data, data + static_cast<size_t>(size) * size * 4u) : Resample(data, w, h, size);
    p.found = true;
    stbi_image_free(data);
    return p;
}

void Fill(std::vector<uint8_t>& px, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) px[i] = r, px[i + 1] = g, px[i + 2] = b, px[i + 3] = a;
}

// A height map stretched over its own range (the 1st to the 99th hundredth of its values) so that
// every layer's relief runs 0 to 1 and the blend's depth means the same for each.
void Stretch(std::vector<uint8_t>& h) {
    uint32_t count[256] = {};
    for (size_t i = 0; i < h.size(); i += 4) ++count[h[i]];
    const size_t total = h.size() / 4u;
    size_t       acc   = 0;
    int          lo = 0, hi = 255;
    for (int v = 0; v < 256; ++v) {
        acc += count[v];
        if (acc <= total / 100u) lo = v;
        if (acc < total - total / 100u) hi = v + 1;
    }
    hi = std::max(hi, lo + 1);
    for (size_t i = 0; i < h.size(); i += 4) h[i] = static_cast<uint8_t>(std::clamp((static_cast<int>(h[i]) - lo) * 255 / (hi - lo), 0, 255));
}

// The noise the rules read, as a picture (one read instead of a dozen hashes a pixel): size x size,
// repeating every kNoiseCells cells of its slowest noise. R, G, B: three unrelated sums of three
// octaves of value noise (as open_world.glsl's owFbm); A: one octave alone.
constexpr int kNoiseCells = 32;

float Hash(int x, int y, int seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(seed) * 2246822519u;
    h          = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xffffu) / 65535.0f;
}

// Value noise at (u, v) cells, repeating every `period` cells.
float ValueNoise(float u, float v, int period, int seed) {
    const int   i = static_cast<int>(std::floor(u)), j = static_cast<int>(std::floor(v));
    const float fu = u - static_cast<float>(i), fv = v - static_cast<float>(j);
    const float su = fu * fu * (3.0f - 2.0f * fu), sv = fv * fv * (3.0f - 2.0f * fv);
    auto        at = [&](int a, int b) { return Hash(((a % period) + period) % period, ((b % period) + period) % period, seed); };
    const float x0 = at(i, j) + (at(i + 1, j) - at(i, j)) * su;
    const float x1 = at(i, j + 1) + (at(i + 1, j + 1) - at(i, j + 1)) * su;
    return x0 + (x1 - x0) * sv;
}

std::vector<uint8_t> NoisePicture(int size) {
    std::vector<uint8_t> px(static_cast<size_t>(size) * size * 4u);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / size * kNoiseCells, v = (static_cast<float>(y) + 0.5f) / size * kNoiseCells;
            uint8_t*    out = &px[(static_cast<size_t>(y) * size + x) * 4u];
            for (int c = 0; c < 3; ++c) {
                float s = 0.0f, a = 0.5f, w = 0.0f;
                for (int o = 0; o < 3; ++o) {
                    const int f = 1 << o;
                    s += a * ValueNoise(u * f + 0.37f * o, v * f + 0.61f * o, kNoiseCells * f, 11 * c + o);
                    w += a, a *= 0.5f;
                }
                out[c] = static_cast<uint8_t>(std::clamp(s / w * 255.0f + 0.5f, 0.0f, 255.0f));
            }
            out[3] = static_cast<uint8_t>(std::clamp(ValueNoise(u, v, kNoiseCells, 97) * 255.0f + 0.5f, 0.0f, 255.0f));
        }
    return px;
}

}  // namespace

std::shared_ptr<LayeredMaterial> LayeredMaterial::Create(const LayeredMaterialDesc& desc, std::string* error) {
    if (desc.layers.empty() || static_cast<int>(desc.layers.size()) > kMax) {
        if (error) *error = "a layered material needs 1 to " + std::to_string(kMax) + " layers, not " + std::to_string(desc.layers.size());
        return nullptr;
    }
    SE_LOAD_SCOPE("layered material: all");
    std::shared_ptr<LayeredMaterial> m(new LayeredMaterial());
    m->desc_       = desc;
    const int size = std::clamp(desc.size, 16, 4096);
    m->desc_.size  = size;
    const int L    = static_cast<int>(desc.layers.size());

    // Every file read at once, on as many threads as there are files; bottom row first, as the
    // engine's other loaders read them (so a normal map's green points up the texture's v).
    stbi_set_flip_vertically_on_load(true);
    std::vector<std::future<Picture>> jobs;
    for (const MaterialLayerDesc& l : desc.layers)
        for (const std::string* f : {&l.colour, &l.height, &l.normal, &l.arm}) jobs.push_back(std::async(std::launch::async, Read, *f, size));
    auto noise = std::async(std::launch::async, NoisePicture, size);
    std::vector<Picture> pics;
    {
        SE_LOAD_SCOPE("layered material: wait for images");
        for (auto& j : jobs) pics.push_back(j.get());
    }

    const size_t texels = static_cast<size_t>(size) * size;
    // 3 slices a layer, and the rules' noise last.
    std::vector<std::vector<uint8_t>> slices(static_cast<size_t>(L) * 3u, std::vector<uint8_t>(texels * 4u));
    for (int k = 0; k < L; ++k) {
        Picture* colour = &pics[k * 4 + 0];
        Picture* height = &pics[k * 4 + 1];
        Picture* normal = &pics[k * 4 + 2];
        Picture* arm    = &pics[k * 4 + 3];
        for (Picture* p : {colour, height, normal, arm})
            if (!p->why.empty()) m->warnings_.push_back(desc.layers[k].name + ": " + p->why);
        std::vector<uint8_t>& c = slices[k * 3 + 0];
        std::vector<uint8_t>& n = slices[k * 3 + 1];
        std::vector<uint8_t>& a = slices[k * 3 + 2];
        if (colour->found) c = std::move(colour->rgba);
        else Fill(c, 128, 128, 128, 255);
        // Its mean brought to the albedo asked for: the tint scaled by target over mean.
        const glm::vec3 want = desc.layers[k].albedo;
        if (want.r >= 0.0f && want.g >= 0.0f && want.b >= 0.0f) {
            double sum[3] = {0.0, 0.0, 0.0};
            for (size_t i = 0; i < texels; ++i)
                for (int ch = 0; ch < 3; ++ch) sum[ch] += c[i * 4u + ch];
            glm::vec3 mean(static_cast<float>(sum[0] / texels), static_cast<float>(sum[1] / texels), static_cast<float>(sum[2] / texels));
            mean /= 255.0f;
            m->desc_.layers[k].tint *= want / glm::max(mean, glm::vec3(0.02f));
        }
        // The relief in the colour's alpha: stretched over its range; flat (a half) with none.
        if (height->found) {
            Stretch(height->rgba);
            for (size_t i = 0; i < texels; ++i) c[i * 4u + 3u] = height->rgba[i * 4u];
        } else {
            for (size_t i = 0; i < texels; ++i) c[i * 4u + 3u] = 128;
        }
        if (normal->found) n = std::move(normal->rgba);
        else Fill(n, 128, 128, 255, 255);
        if (arm->found) a = std::move(arm->rgba);
        else Fill(a, 255, 230, 0, 255);
    }

    slices.push_back(noise.get());
    // The paint, after the noise (only when given, and of the right size).
    const bool painted = desc.paint.size() == texels * 4u && desc.paintRect.z > 0.0f && desc.paintRect.w > 0.0f;
    if (!desc.paint.empty() && !painted) m->warnings_.push_back("paint: not size x size RGBA, or no rectangle: left out");
    if (painted) slices.push_back(desc.paint);
    m->painted_ = painted;
    const bool painted2 = painted && desc.paint2.size() == texels * 4u;
    if (!desc.paint2.empty() && !painted2) m->warnings_.push_back("paint2: not size x size RGBA, or no paint: left out");
    if (painted2) slices.push_back(desc.paint2);
    m->painted2_ = painted2;

    SE_LOAD_SCOPE("layered material: gpu upload and mips");
    int levels = 1;
    while ((size >> levels) > 0) ++levels;
    glGenTextures(1, &m->array_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, m->array_);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, levels, GL_RGBA8, size, size, static_cast<GLsizei>(slices.size()));
    for (int s = 0; s < static_cast<int>(slices.size()); ++s) glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, slices[s].data());
    glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);

    for (const std::string& w : m->warnings_) SE_LOG_WARN("LayeredMaterial: {}", w);
    SE_LOG_INFO("LayeredMaterial: {} layers, {} px, {} slices", L, size, slices.size());
    return m;
}

LayeredMaterial::~LayeredMaterial() {
    if (array_) glDeleteTextures(1, &array_);
}

void LayeredMaterial::Apply(Shader& shader, int unit, int debug) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, array_);
    glm::vec4 where[kMax], slope[kMax], look[kMax], tint[kMax], paint[kMax];
    const int L = std::min(Count(), kMax);
    for (int k = 0; k < L; ++k) {
        const MaterialLayerDesc& l = desc_.layers[k];
        where[k] = {l.heightLo, l.heightHi, std::max(l.heightSoft, 1e-3f), l.base};
        slope[k] = {l.slopeLo, l.slopeHi, std::max(l.slopeSoft, 1e-3f), l.noise};
        look[k]  = {1.0f / std::max(l.tile, 0.01f), l.noiseScale, l.roughness, (l.fillsHollows ? 1.0f : 0.0f) + (l.triplanar ? 2.0f : 0.0f)};
        tint[k]  = {l.tint, std::clamp(l.patches, 0.0f, 1.0f)};
        const bool read = (painted_ && l.paint >= 0 && l.paint < 4) || (painted2_ && l.paint >= 4 && l.paint < 8);
        paint[k]        = {read ? static_cast<float>(l.paint) : -1.0f, std::max(l.paintSoft, 1e-3f), l.paintInverse ? 1.0f : 0.0f, l.paintLevel};
    }
    shader.setInt("uLayerCount", L);
    shader.setVec4Array("uLayerWhere", where, L);
    shader.setVec4Array("uLayerSlope", slope, L);
    shader.setVec4Array("uLayerLook", look, L);
    shader.setVec4Array("uLayerTint", tint, L);
    shader.setVec4Array("uLayerPaint", paint, L);
    const glm::vec4& r = desc_.paintRect;
    shader.setVec4("uLayersPaint", painted_ ? glm::vec4(r.x, r.y, 1.0f / r.z, 1.0f / r.w) : glm::vec4(0.0f));
    shader.setVec4("uLayersAll", glm::vec4(std::max(desc_.blendDepth, 0.01f), static_cast<float>(debug), painted2_ ? 1.0f : 0.0f, 0.0f));
    shader.setVec4("uLayersWet", glm::vec4(desc_.wetTop, std::max(desc_.wetSoft, 1e-3f), desc_.wetBottom, desc_.wetGlossTop));
}

}  // namespace se
