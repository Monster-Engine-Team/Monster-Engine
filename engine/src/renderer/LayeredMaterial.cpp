#include "engine/renderer/LayeredMaterial.h"

#include <glad/glad.h>
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <future>
#include <utility>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/core/DiskCache.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/BlockTextureCache.h"

namespace se {

namespace {

// One picture brought to size x size, RGBA8, rows from the bottom (as GL reads them).
struct Picture {
    std::vector<uint8_t> rgba;
    bool                 found  = false;
    bool                 broken = false;  // there, but not an image that can be read
};

bool IsThere(const std::string& path) { return !path.empty() && std::filesystem::exists(path); }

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
    if (!IsThere(path)) return p;
    SE_LOAD_SCOPE("layered material: one image (threads)");
    stbi_set_flip_vertically_on_load_thread(1);
    int      w = 0, h = 0, n = 0;
    uint8_t* data = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!data) {
        p.broken = true;
        return p;
    }
    p.rgba  = (w == size && h == size) ? std::vector<uint8_t>(data, data + static_cast<size_t>(size) * size * 4u) : Resample(data, w, h, size);
    p.found = true;
    stbi_image_free(data);
    return p;
}

std::vector<uint8_t> Flat(int size, const std::array<uint8_t, 4>& texel) {
    std::vector<uint8_t> px(static_cast<size_t>(size) * size * 4u);
    for (size_t i = 0; i < px.size(); i += 4) std::copy(texel.begin(), texel.end(), px.begin() + static_cast<std::ptrdiff_t>(i));
    return px;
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
constexpr int kNoiseCells   = 32;
constexpr int kNoiseVersion = 1;  // raised when NoisePicture gives other texels: part of its cache key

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

enum class SliceKind { Colour, Normal, Arm, Noise, Paint };

// Raised when the same files would give a layer's slices other texels: part of their cache keys.
constexpr int kLayerSliceVersion = 1;

// What one slice of the array is made from.
struct SliceSource {
    SliceKind                   kind = SliceKind::Colour;
    std::string                 file;             // the layer's colour, normal or ARM
    std::string                 height;           // Colour: the relief that goes in its alpha
    const std::vector<uint8_t>* paint = nullptr;  // Paint: size x size texels
};

// A slice's note: xyz the mean of its colour (0..1, Colour only), w which of its files are broken.
constexpr int kFileBroken = 1, kHeightBroken = 2;

struct SliceTexels {
    std::vector<uint8_t> rgba;
    glm::vec4            note{0.0f};
};

glm::vec3 MeanColour(const std::vector<uint8_t>& rgba) {
    const size_t texels = rgba.size() / 4u;
    double       sum[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < texels; ++i)
        for (int c = 0; c < 3; ++c) sum[c] += rgba[i * 4u + c];
    glm::vec3 mean(static_cast<float>(sum[0] / texels), static_cast<float>(sum[1] / texels), static_cast<float>(sum[2] / texels));
    mean /= 255.0f;
    return mean;
}

SliceTexels ColourSlice(const SliceSource& source, int size) {
    Picture     colour = Read(source.file, size);
    Picture     height = Read(source.height, size);
    SliceTexels slice;
    slice.rgba       = colour.found ? std::move(colour.rgba) : Flat(size, {128, 128, 128, 255});
    const int broken = (colour.broken ? kFileBroken : 0) + (height.broken ? kHeightBroken : 0);
    slice.note       = glm::vec4(MeanColour(slice.rgba), static_cast<float>(broken));
    if (height.found) Stretch(height.rgba);
    for (size_t i = 0; i < slice.rgba.size(); i += 4) slice.rgba[i + 3] = height.found ? height.rgba[i] : 128;
    return slice;
}

SliceTexels FileSlice(const SliceSource& source, int size, const std::array<uint8_t, 4>& without) {
    Picture     picture = Read(source.file, size);
    SliceTexels slice;
    slice.rgba   = picture.found ? std::move(picture.rgba) : Flat(size, without);
    slice.note.w = static_cast<float>(picture.broken ? kFileBroken : 0);
    return slice;
}

SliceTexels MakeSlice(const SliceSource& source, int size) {
    switch (source.kind) {
        case SliceKind::Colour: return ColourSlice(source, size);
        case SliceKind::Normal: return FileSlice(source, size, {128, 128, 255, 255});
        case SliceKind::Arm: return FileSlice(source, size, {255, 230, 0, 255});
        case SliceKind::Noise: return {NoisePicture(size)};
        case SliceKind::Paint: return {*source.paint};
    }
    return {};
}

// The key of a layer's slice: the files that are there, and which ones those are.
bool LayerSliceKey(const SliceSource& source, int size, uint64_t& key) {
    const char* use  = source.kind == SliceKind::Colour ? "layered colour" : source.kind == SliceKind::Normal ? "layered normal" : "layered arm";
    const bool  file = IsThere(source.file), height = IsThere(source.height);
    const std::initializer_list<float> options = {static_cast<float>(size), static_cast<float>(kLayerSliceVersion), file ? 1.0f : 0.0f,
                                                  height ? 1.0f : 0.0f};
    if (file && height) return BlockPictureKey({source.file, source.height}, use, options, key);
    if (file || height) return BlockPictureKey({file ? source.file : source.height}, use, options, key);
    return BlockPictureKey({}, use, options, key);
}

bool SliceKey(const SliceSource& source, int size, uint64_t& key) {
    if (source.kind == SliceKind::Noise)
        return BlockPictureKey({}, "layered noise", {static_cast<float>(size), static_cast<float>(kNoiseVersion)}, key);
    if (source.kind != SliceKind::Paint) return LayerSliceKey(source, size, key);
    // Painted at run time, from no file: known by its texels.
    key = Hasher().Str("layered paint").Pod(kBlockEncoderVersion).Pod(size).Vec(*source.paint).Value();
    return true;
}

int LevelCount(int size) {
    int levels = 1;
    while ((size >> levels) > 0) ++levels;
    return levels;
}

// Normals are kept as they are: ground's are too fine-grained for blocks, 3 to 7 degrees off in BC7.
BlockFormat FormatOf(SliceKind kind) { return kind == SliceKind::Normal ? BlockFormat::None : BlockFormat::Bc7; }

bool FitsArray(const BlockPicture& p, BlockFormat format, int size) {
    return p.format == format && p.w == size && p.h == size && p.levels.size() == static_cast<size_t>(LevelCount(size));
}

BlockPicture MakeBlockSlice(const SliceSource& source, int size) {
    uint64_t key = 0;
    if (!SliceKey(source, size, key)) {  // a file that is there but cannot be opened: as with none
        BlockPicture without = MakeBlockSlice({source.kind}, size);
        without.note.w       = static_cast<float>(kFileBroken + kHeightBroken);
        return without;
    }
    BlockPicture cached;
    if (ReadBlockPicture(key, cached) && FitsArray(cached, FormatOf(source.kind), size)) return cached;
    SliceTexels     slice = MakeSlice(source, size);
    const glm::vec4 note  = slice.note;
    return MakeBlockPicture(key, MipLevels(std::move(slice.rgba), size, size), size, size, {.format = FormatOf(source.kind), .note = note});
}

// In the array's order: two a layer, the noise, the paint.
std::vector<SliceSource> SliceSources(const LayeredMaterialDesc& desc, bool painted, bool painted2) {
    std::vector<SliceSource> sources;
    for (const MaterialLayerDesc& l : desc.layers) {
        sources.push_back({SliceKind::Colour, l.colour, l.height});
        sources.push_back({SliceKind::Arm, l.arm});
    }
    sources.push_back({SliceKind::Noise});
    if (painted) sources.push_back({SliceKind::Paint, {}, {}, &desc.paint});
    if (painted2) sources.push_back({SliceKind::Paint, {}, {}, &desc.paint2});
    return sources;
}

std::vector<SliceSource> NormalSources(const LayeredMaterialDesc& desc) {
    std::vector<SliceSource> sources;
    for (const MaterialLayerDesc& l : desc.layers) sources.push_back({SliceKind::Normal, l.normal});
    return sources;
}

// One job a slice, its images read (and its blocks made) in it: the pictures being worked on are
// never more than the loading threads.
template <class Slice>
std::vector<std::future<Slice>> StartSlices(Slice (*make)(const SliceSource&, int), const std::vector<SliceSource>& sources, int size) {
    std::vector<std::future<Slice>> jobs;
    for (const SliceSource& source : sources) jobs.push_back(LoadJobs().Submit(make, source, size));
    return jobs;
}

template <class Slice>
Slice Await(std::future<Slice>& job) {
    SE_LOAD_SCOPE("layered material: wait for images");
    return job.get();
}

// Both fill the bound array, all its levels, and give each slice's note.
std::vector<glm::vec4> Fill(std::vector<std::future<BlockPicture>>& jobs, BlockFormat blocks, int size) {
    const bool             exact  = blocks == BlockFormat::None;
    const GLenum           format = exact ? GL_RGBA8 : GlBlockFormat(blocks);
    std::vector<glm::vec4> notes;
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, LevelCount(size), format, size, size, static_cast<GLsizei>(jobs.size()));
    for (size_t s = 0; s < jobs.size(); ++s) {
        const BlockPicture slice = Await(jobs[s]);
        notes.push_back(slice.note);
        SE_LOAD_SCOPE("layered material: gpu upload and mips");
        for (int l = 0; l < static_cast<int>(slice.levels.size()); ++l) {
            const int side = std::max(size >> l, 1);
            if (exact) glTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, static_cast<GLint>(s), side, side, 1, GL_RGBA, GL_UNSIGNED_BYTE, slice.levels[l].data);
            else glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, static_cast<GLint>(s), side, side, 1, format,
                                           static_cast<GLsizei>(slice.levels[l].size), slice.levels[l].data);
        }
    }
    return notes;
}

std::vector<glm::vec4> Fill(std::vector<std::future<SliceTexels>>& jobs, BlockFormat, int size) {
    std::vector<glm::vec4> notes;
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, LevelCount(size), GL_RGBA8, size, size, static_cast<GLsizei>(jobs.size()));
    for (size_t s = 0; s < jobs.size(); ++s) {
        const SliceTexels slice = Await(jobs[s]);
        notes.push_back(slice.note);
        SE_LOAD_SCOPE("layered material: gpu upload and mips");
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(s), size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, slice.rgba.data());
    }
    SE_LOAD_SCOPE("layered material: gpu upload and mips");
    glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    return notes;
}

void SetSampling() {
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
}

uint32_t NewArray() {
    uint32_t id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D_ARRAY, id);
    return id;
}

struct FilledArray {
    uint32_t               id = 0;
    std::vector<glm::vec4> notes;  // a slice each
};

// Both arrays, the images of both read at the same time.
template <class Slice>
std::array<FilledArray, 2> MakeArrays(Slice (*make)(const SliceSource&, int), const std::array<std::vector<SliceSource>, 2>& sources, int size) {
    std::array<std::vector<std::future<Slice>>, 2> jobs = {StartSlices(make, sources[0], size), StartSlices(make, sources[1], size)};
    std::array<FilledArray, 2>                     arrays;
    for (size_t a = 0; a < 2; ++a) {
        arrays[a].id    = NewArray();
        arrays[a].notes = Fill(jobs[a], FormatOf(sources[a].front().kind), size);
        SetSampling();
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    return arrays;
}

void WarnOfFile(const std::string& path, bool broken, const std::string& layer, std::vector<std::string>& warnings) {
    if (path.empty()) return;
    if (!std::filesystem::exists(path)) warnings.push_back(layer + ": not there: " + path);
    else if (broken) warnings.push_back(layer + ": could not be read: " + path);
}

// The colour's mean brought to the albedo asked for: the tint scaled by target over mean.
void MatchAlbedo(MaterialLayerDesc& layer, const glm::vec3& mean) {
    const glm::vec3 want = layer.albedo;
    if (want.r >= 0.0f && want.g >= 0.0f && want.b >= 0.0f) layer.tint *= want / glm::max(mean, glm::vec3(0.02f));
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

    // The paint only when given, and of the right size.
    const size_t bytes = static_cast<size_t>(size) * size * 4u;
    m->painted_        = desc.paint.size() == bytes && desc.paintRect.z > 0.0f && desc.paintRect.w > 0.0f;
    m->painted2_       = m->painted_ && desc.paint2.size() == bytes;

    const std::array<std::vector<SliceSource>, 2> sources = {SliceSources(m->desc_, m->painted_, m->painted2_), NormalSources(m->desc_)};
    const bool                                    blocks  = BlockTexturesOn() && BlockSized(size, size);
    const std::array<FilledArray, 2>              arrays  = blocks ? MakeArrays(&MakeBlockSlice, sources, size) : MakeArrays(&MakeSlice, sources, size);
    m->array_   = arrays[0].id;
    m->normals_ = arrays[1].id;

    for (size_t k = 0; k < m->desc_.layers.size(); ++k) {
        MaterialLayerDesc& layer = m->desc_.layers[k];
        for (const auto& [a, s] : {std::pair<size_t, size_t>{0, k * 2}, {0, k * 2 + 1}, {1, k}}) {
            const SliceSource& source = sources[a][s];
            const int          broken = static_cast<int>(arrays[a].notes[s].w);
            WarnOfFile(source.file, (broken & kFileBroken) != 0, layer.name, m->warnings_);
            WarnOfFile(source.height, (broken & kHeightBroken) != 0, layer.name, m->warnings_);
            if (source.kind == SliceKind::Colour) MatchAlbedo(layer, glm::vec3(arrays[a].notes[s]));
        }
    }
    if (!desc.paint.empty() && !m->painted_) m->warnings_.push_back("paint: not size x size RGBA, or no rectangle: left out");
    if (!desc.paint2.empty() && !m->painted2_) m->warnings_.push_back("paint2: not size x size RGBA, or no paint: left out");
    for (const std::string& w : m->warnings_) SE_LOG_WARN("LayeredMaterial: {}", w);
    SE_LOG_INFO("LayeredMaterial: {} layers, {} px, {} slices, {}", m->Count(), size, sources[0].size() + sources[1].size(), blocks ? "BC7" : "RGBA8");
    return m;
}

LayeredMaterial::~LayeredMaterial() {
    if (array_) glDeleteTextures(1, &array_);
    if (normals_) glDeleteTextures(1, &normals_);
}

void LayeredMaterial::Apply(Shader& shader, int debug) const {
    glActiveTexture(GL_TEXTURE0 + kNormalUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, normals_);
    glActiveTexture(GL_TEXTURE0 + kUnit);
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
