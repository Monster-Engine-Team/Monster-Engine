#include "engine/resources/SceneImport.h"

#include <assimp/GltfMaterial.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <stb_image.h>

#include <algorithm>
#include <assimp/Importer.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/core/LoadProfile.h"

namespace se {

namespace fs = std::filesystem;

namespace {

// Bump when what the copy holds, or how it is made, changes.
constexpr uint32_t kCacheVersion  = 3;
constexpr char     kCacheMagic[8] = {'S', 'E', 'S', 'C', 'E', 'N', 'E', '1'};

glm::mat4 ToGlm(const aiMatrix4x4& m) {
    return glm::transpose(glm::mat4(m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4, m.c1, m.c2,
                                    m.c3, m.c4, m.d1, m.d2, m.d3, m.d4));
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// --- how much of a colour map is see-through ----------------------------------------------------

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// The share of texels whose alpha is under one half, read from a small level of the picture. -1:
// the picture has no alpha (or could not be read).
float AlphaShare(const std::string& path) {
    if (path.empty()) return -1.0f;
    if (Lower(fs::path(path).extension().string()) == ".dds") {
        std::ifstream f(path, std::ios::binary);
        uint8_t       h[128] = {};
        f.read(reinterpret_cast<char*>(h), sizeof h);
        if (f.gcount() != 128 || std::memcmp(h, "DDS ", 4) != 0) return -1.0f;
        const uint32_t four = U32(h + 84);
        const bool     dxt5 = four == 0x35545844u, dxt3 = four == 0x33545844u;  // "DXT5", "DXT3"
        if (!dxt5 && !dxt3) return -1.0f;
        int       w = static_cast<int>(U32(h + 16)), ht = static_cast<int>(U32(h + 12));
        const int levels =
            (U32(h + 8) & 0x20000u) && U32(h + 28) ? static_cast<int>(U32(h + 28)) : 1;
        size_t at = 128;
        int    l  = 0;
        // The first level of 128 texels across or less (at least a block).
        while (l + 1 < levels && std::max(w, ht) > 128 && std::min(w, ht) > 4) {
            at += static_cast<size_t>((w + 3) / 4) * ((ht + 3) / 4) * 16;
            w = std::max(w / 2, 1), ht = std::max(ht / 2, 1), ++l;
        }
        const size_t         blocks = static_cast<size_t>((w + 3) / 4) * ((ht + 3) / 4);
        std::vector<uint8_t> data(blocks * 16);
        f.seekg(static_cast<std::streamoff>(at));
        f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (static_cast<size_t>(f.gcount()) != data.size()) return -1.0f;
        size_t under = 0, all = 0;
        for (size_t b = 0; b < blocks; ++b) {
            const uint8_t* p = data.data() + b * 16;
            if (dxt3) {
                for (int i = 0; i < 16; ++i) under += ((p[i / 2] >> ((i % 2) * 4)) & 0xF) < 8;
            } else {
                const int a0 = p[0], a1 = p[1];
                int       pal[8] = {a0, a1};
                if (a0 > a1)
                    for (int i = 1; i < 7; ++i) pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
                else {
                    for (int i = 1; i < 5; ++i) pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
                    pal[6] = 0, pal[7] = 255;
                }
                uint64_t bits = 0;
                for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(p[2 + i]) << (8 * i);
                for (int i = 0; i < 16; ++i) under += pal[(bits >> (3 * i)) & 7] < 128;
            }
            all += 16;
        }
        return all ? static_cast<float>(under) / static_cast<float>(all) : -1.0f;
    }
    int x = 0, y = 0, n = 0;
    if (!stbi_info(path.c_str(), &x, &y, &n) || (n != 2 && n != 4)) return -1.0f;
    unsigned char* d = stbi_load(path.c_str(), &x, &y, &n, 4);
    if (!d) return -1.0f;
    size_t under = 0;
    for (size_t i = 0; i < static_cast<size_t>(x) * y; ++i) under += d[i * 4 + 3] < 128;
    stbi_image_free(d);
    return static_cast<float>(under) / static_cast<float>(std::max(x * y, 1));
}

// --- the copy beside the file -------------------------------------------------------------------

struct Writer {
    std::ofstream f;
    void          Raw(const void* p, size_t n) {
        f.write(static_cast<const char*>(p), static_cast<std::streamsize>(n));
    }
    template <class T>
    void Pod(const T& v) {
        Raw(&v, sizeof v);
    }
    void Str(const std::string& s) {
        Pod(static_cast<uint32_t>(s.size()));
        Raw(s.data(), s.size());
    }
    template <class T>
    void Vec(const std::vector<T>& v) {
        Pod(static_cast<uint64_t>(v.size()));
        Raw(v.data(), v.size() * sizeof(T));
    }
};

struct Reader {
    std::ifstream f;
    bool          ok = true;
    void          Raw(void* p, size_t n) {
        f.read(static_cast<char*>(p), static_cast<std::streamsize>(n));
        ok = ok && static_cast<size_t>(f.gcount()) == n;
    }
    template <class T>
    void Pod(T& v) {
        Raw(&v, sizeof v);
    }
    void Str(std::string& s) {
        uint32_t n = 0;
        Pod(n);
        if (!ok || n > (1u << 20)) return void(ok = false);
        s.resize(n);
        Raw(s.data(), n);
    }
    template <class T>
    void Vec(std::vector<T>& v) {
        uint64_t n = 0;
        Pod(n);
        if (!ok || n > (1ull << 32)) return void(ok = false);
        v.resize(static_cast<size_t>(n));
        Raw(v.data(), v.size() * sizeof(T));
    }
};

struct Key {
    uint64_t size   = 0;
    int64_t  time   = 0;
    float    scale  = 0.0f;
    uint32_t packed = 0;
    bool     operator==(const Key& o) const {
        return size == o.size && time == o.time && scale == o.scale && packed == o.packed;
    }
};

Key KeyOf(const std::string& path, const SceneImportOptions& o) {
    Key             k;
    std::error_code e;
    k.size   = static_cast<uint64_t>(fs::file_size(path, e));
    k.time   = static_cast<int64_t>(fs::last_write_time(path, e).time_since_epoch().count());
    k.scale  = o.scale;
    k.packed = o.specularIsPacked ? 1u : 0u;
    return k;
}

void WriteMaterial(Writer& w, const ImportedMaterial& m) {
    w.Str(m.name), w.Str(m.albedo), w.Str(m.normal), w.Str(m.packed), w.Str(m.occlusion),
        w.Str(m.emissive);
    w.Pod(m.baseColor), w.Pod(m.emissiveColor), w.Pod(m.emissiveStrength), w.Pod(m.roughness),
        w.Pod(m.metallic);
    w.Pod(m.alphaCutoff), w.Pod(m.twoSided), w.Pod(m.seeThrough), w.Pod(m.opacity);
}
void ReadMaterial(Reader& r, ImportedMaterial& m) {
    r.Str(m.name), r.Str(m.albedo), r.Str(m.normal), r.Str(m.packed), r.Str(m.occlusion),
        r.Str(m.emissive);
    r.Pod(m.baseColor), r.Pod(m.emissiveColor), r.Pod(m.emissiveStrength), r.Pod(m.roughness),
        r.Pod(m.metallic);
    r.Pod(m.alphaCutoff), r.Pod(m.twoSided), r.Pod(m.seeThrough), r.Pod(m.opacity);
}

bool SaveCopy(const std::string& file, const Key& key, const ImportedScene& s) {
    Writer w;
    w.f.open(file, std::ios::binary | std::ios::trunc);
    if (!w.f) return false;
    w.Raw(kCacheMagic, 8), w.Pod(kCacheVersion), w.Pod(key);
    w.Pod(s.lo), w.Pod(s.hi), w.Pod(s.unitScale), w.Pod(s.triangles), w.Pod(s.vertices);
    w.Pod(static_cast<uint64_t>(s.materials.size()));
    for (const auto& m : s.materials) WriteMaterial(w, m);
    w.Pod(static_cast<uint64_t>(s.meshes.size()));
    for (const auto& m : s.meshes) {
        w.Str(m.name), w.Pod(m.material);
        w.Vec(m.positions), w.Vec(m.normals), w.Vec(m.tangents), w.Vec(m.uvs), w.Vec(m.indices);
    }
    w.Pod(static_cast<uint64_t>(s.lights.size()));
    for (const auto& l : s.lights) {
        w.Str(l.name), w.Pod(l.kind), w.Pod(l.position), w.Pod(l.direction), w.Pod(l.color),
            w.Pod(l.range);
        w.Pod(l.innerAngle), w.Pod(l.outerAngle), w.Pod(l.size);
    }
    w.Pod(static_cast<uint64_t>(s.cameras.size()));
    for (const auto& c : s.cameras)
        w.Str(c.name), w.Pod(c.position), w.Pod(c.target), w.Pod(c.up), w.Pod(c.fovY);
    return static_cast<bool>(w.f);
}

bool LoadCopy(const std::string& file, const Key& key, ImportedScene& s) {
    Reader r;
    r.f.open(file, std::ios::binary);
    if (!r.f) return false;
    char     magic[8] = {};
    uint32_t version  = 0;
    Key      k;
    r.Raw(magic, 8), r.Pod(version), r.Pod(k);
    if (!r.ok || std::memcmp(magic, kCacheMagic, 8) != 0 || version != kCacheVersion || !(k == key))
        return false;
    r.Pod(s.lo), r.Pod(s.hi), r.Pod(s.unitScale), r.Pod(s.triangles), r.Pod(s.vertices);
    uint64_t n = 0;
    r.Pod(n);
    if (!r.ok || n > (1u << 24)) return false;
    s.materials.resize(static_cast<size_t>(n));
    for (auto& m : s.materials) ReadMaterial(r, m);
    r.Pod(n);
    if (!r.ok || n > (1u << 24)) return false;
    s.meshes.resize(static_cast<size_t>(n));
    for (auto& m : s.meshes) {
        r.Str(m.name), r.Pod(m.material);
        r.Vec(m.positions), r.Vec(m.normals), r.Vec(m.tangents), r.Vec(m.uvs), r.Vec(m.indices);
    }
    r.Pod(n);
    if (!r.ok || n > (1u << 20)) return false;
    s.lights.resize(static_cast<size_t>(n));
    for (auto& l : s.lights) {
        r.Str(l.name), r.Pod(l.kind), r.Pod(l.position), r.Pod(l.direction), r.Pod(l.color),
            r.Pod(l.range);
        r.Pod(l.innerAngle), r.Pod(l.outerAngle), r.Pod(l.size);
    }
    r.Pod(n);
    if (!r.ok || n > (1u << 20)) return false;
    s.cameras.resize(static_cast<size_t>(n));
    for (auto& c : s.cameras)
        r.Str(c.name), r.Pod(c.position), r.Pod(c.target), r.Pod(c.up), r.Pod(c.fovY);
    return r.ok;
}

// --- through assimp -----------------------------------------------------------------------------

struct Build {
    const aiScene*                             scene = nullptr;
    fs::path                                   dir;
    float                                      scale = 1.0f;
    std::unordered_map<std::string, glm::mat4> nodes;  // world transforms by node name
    ImportedScene*                             out         = nullptr;
    int                                        missingMaps = 0;

    std::string Resolve(const aiString& given) {
        std::string p = given.C_Str();
        if (p.empty() || p[0] == '*') return {};  // embedded pictures are not read
        std::replace(p.begin(), p.end(), '\\', '/');
        const fs::path  asGiven(p), name = asGiven.filename();
        const fs::path  tries[] = {asGiven, dir / asGiven, dir / name, dir / "Textures" / name,
                                   dir / "textures" / name};
        std::error_code e;
        for (const auto& t : tries)
            if (fs::is_regular_file(t, e)) return fs::weakly_canonical(t, e).string();
        ++missingMaps;
        return {};
    }

    std::string Map(const aiMaterial* m, std::initializer_list<aiTextureType> types) {
        for (aiTextureType t : types)
            if (m->GetTextureCount(t) > 0) {
                aiString p;
                if (m->GetTexture(t, 0, &p) == AI_SUCCESS) {
                    std::string r = Resolve(p);
                    if (!r.empty()) return r;
                }
            }
        return {};
    }

    void Material(const aiMaterial* m, const SceneImportOptions& o) {
        ImportedMaterial im;
        aiString         name;
        if (m->Get(AI_MATKEY_NAME, name) == AI_SUCCESS) im.name = name.C_Str();
        im.albedo = Map(m, {aiTextureType_BASE_COLOR, aiTextureType_DIFFUSE});
        im.normal =
            Map(m, {aiTextureType_NORMAL_CAMERA, aiTextureType_NORMALS, aiTextureType_HEIGHT});
        im.packed = o.specularIsPacked ? Map(m, {aiTextureType_SPECULAR}) : std::string();
        if (im.packed.empty())
            im.packed = Map(m, {aiTextureType_UNKNOWN, aiTextureType_METALNESS,
                                aiTextureType_DIFFUSE_ROUGHNESS});
        im.emissive = Map(m, {aiTextureType_EMISSION_COLOR, aiTextureType_EMISSIVE});
        // glTF's occlusion map (assimp files it as a light map). Never the packed specular map's
        // red: the Bistro's is 0 throughout (its README says occlusion), and 0 there is black under
        // the sun too.
        im.occlusion = Map(m, {aiTextureType_AMBIENT_OCCLUSION, aiTextureType_LIGHTMAP});

        aiColor4D c4;
        aiColor3D c3;
        float     f = 0.0f;
        if (m->Get(AI_MATKEY_BASE_COLOR, c4) == AI_SUCCESS)
            im.baseColor = {c4.r, c4.g, c4.b, c4.a};
        else if (m->Get(AI_MATKEY_COLOR_DIFFUSE, c3) == AI_SUCCESS)
            im.baseColor = {c3.r, c3.g, c3.b, 1.0f};
        // An FBX's diffuse colour beside a map is the tool's placeholder, not a tint.
        if (!im.albedo.empty() && m->Get(AI_MATKEY_BASE_COLOR, c4) != AI_SUCCESS)
            im.baseColor = glm::vec4(1.0f);
        if (m->Get(AI_MATKEY_OPACITY, f) == AI_SUCCESS) im.opacity = std::clamp(f, 0.0f, 1.0f);
        im.baseColor.a *= im.opacity;
        if (m->Get(AI_MATKEY_COLOR_EMISSIVE, c3) == AI_SUCCESS)
            im.emissiveColor = {c3.r, c3.g, c3.b};
        if (!im.emissive.empty() &&
            im.emissiveColor.r + im.emissiveColor.g + im.emissiveColor.b < 1e-4f)
            im.emissiveColor = glm::vec3(1.0f);
        if (m->Get(AI_MATKEY_EMISSIVE_INTENSITY, f) == AI_SUCCESS && f > 0.0f)
            im.emissiveStrength = f;
        const bool hasRough = m->Get(AI_MATKEY_ROUGHNESS_FACTOR, f) == AI_SUCCESS;
        im.roughness        = hasRough ? f : (im.packed.empty() ? 0.8f : 1.0f);
        im.metallic         = m->Get(AI_MATKEY_METALLIC_FACTOR, f) == AI_SUCCESS
                                  ? f
                                  : (im.packed.empty() ? 0.0f : 1.0f);
        int two             = 0;
        if (m->Get(AI_MATKEY_TWOSIDED, two) == AI_SUCCESS) im.twoSided = two != 0;

        // Cut out: glTF says so; otherwise where the colour map is see-through in places.
        aiString mode;
        if (m->Get(AI_MATKEY_GLTF_ALPHAMODE, mode) == AI_SUCCESS) {
            const std::string s = mode.C_Str();
            if (s == "MASK") {
                im.alphaCutoff = 0.5f;
                if (m->Get(AI_MATKEY_GLTF_ALPHACUTOFF, f) == AI_SUCCESS) im.alphaCutoff = f;
            } else if (s == "BLEND")
                im.seeThrough = true;
        } else if (AlphaShare(im.albedo) > 0.01f) {
            im.alphaCutoff = 0.5f;
            im.twoSided    = true;  // (leaves and cloth: seen from both sides)
        }
        if (im.opacity < 0.99f) im.seeThrough = true;
        out->materials.push_back(std::move(im));
    }

    void Mesh(const aiMesh* m, const glm::mat4& world) {
        if (!(m->mPrimitiveTypes & aiPrimitiveType_TRIANGLE) || m->mNumVertices == 0) return;
        ImportedMesh im;
        im.name                  = m->mName.C_Str();
        im.material              = static_cast<int>(m->mMaterialIndex);
        const glm::mat4 W        = glm::mat4(glm::vec4(scale, 0, 0, 0), glm::vec4(0, scale, 0, 0),
                                             glm::vec4(0, 0, scale, 0), glm::vec4(0, 0, 0, 1)) *
                                   world;
        const glm::mat3 N        = glm::transpose(glm::inverse(glm::mat3(W)));
        const bool      mirrored = glm::determinant(glm::mat3(W)) < 0.0f;
        const uint32_t  n        = m->mNumVertices;
        im.positions.resize(n), im.normals.resize(n), im.uvs.resize(n), im.tangents.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            const aiVector3D& p = m->mVertices[i];
            im.positions[i]     = glm::vec3(W * glm::vec4(p.x, p.y, p.z, 1.0f));
            glm::vec3 nn(0.0f, 1.0f, 0.0f);
            if (m->mNormals)
                nn = glm::normalize(
                    N * glm::vec3(m->mNormals[i].x, m->mNormals[i].y, m->mNormals[i].z));
            if (!std::isfinite(nn.x)) nn = glm::vec3(0.0f, 1.0f, 0.0f);
            im.normals[i] = nn;
            if (m->mTextureCoords[0])
                im.uvs[i] = {m->mTextureCoords[0][i].x, m->mTextureCoords[0][i].y};
            if (m->mTangents && m->mBitangents) {
                glm::vec3 t = glm::mat3(W) *
                              glm::vec3(m->mTangents[i].x, m->mTangents[i].y, m->mTangents[i].z);
                glm::vec3 b = glm::mat3(W) * glm::vec3(m->mBitangents[i].x, m->mBitangents[i].y,
                                                       m->mBitangents[i].z);
                t           = t - nn * glm::dot(nn, t);
                const float len = glm::length(t);
                if (len > 1e-8f && std::isfinite(len)) {
                    t /= len;
                    im.tangents[i] =
                        glm::vec4(t, glm::dot(glm::cross(nn, t), b) < 0.0f ? -1.0f : 1.0f);
                }
            }
        }
        im.indices.reserve(static_cast<size_t>(m->mNumFaces) * 3);
        for (uint32_t f = 0; f < m->mNumFaces; ++f) {
            const aiFace& face = m->mFaces[f];
            if (face.mNumIndices != 3) continue;
            if (mirrored)
                im.indices.insert(im.indices.end(),
                                  {face.mIndices[0], face.mIndices[2], face.mIndices[1]});
            else
                im.indices.insert(im.indices.end(),
                                  {face.mIndices[0], face.mIndices[1], face.mIndices[2]});
        }
        if (im.indices.empty()) return;
        out->triangles += im.indices.size() / 3;
        out->vertices += n;
        out->meshes.push_back(std::move(im));
    }

    void Walk(const aiNode* node, const glm::mat4& parent) {
        const glm::mat4 world      = parent * ToGlm(node->mTransformation);
        nodes[node->mName.C_Str()] = world;
        for (uint32_t i = 0; i < node->mNumMeshes; ++i)
            Mesh(scene->mMeshes[node->mMeshes[i]], world);
        for (uint32_t i = 0; i < node->mNumChildren; ++i) Walk(node->mChildren[i], world);
    }

    glm::mat4 NodeWorld(const aiString& name) const {
        auto            it = nodes.find(name.C_Str());
        const glm::mat4 S  = glm::mat4(glm::vec4(scale, 0, 0, 0), glm::vec4(0, scale, 0, 0),
                                       glm::vec4(0, 0, scale, 0), glm::vec4(0, 0, 0, 1));
        return S * (it != nodes.end() ? it->second : glm::mat4(1.0f));
    }

    void Lights() {
        for (uint32_t i = 0; i < scene->mNumLights; ++i) {
            const aiLight*  l = scene->mLights[i];
            const glm::mat4 W = NodeWorld(l->mName);
            ImportedLight   il;
            il.name = l->mName.C_Str();
            switch (l->mType) {
                case aiLightSource_DIRECTIONAL:
                    il.kind = ImportedLight::Directional;
                    break;
                case aiLightSource_SPOT:
                    il.kind = ImportedLight::Spot;
                    break;
                case aiLightSource_AREA:
                    il.kind = ImportedLight::Area;
                    break;
                default:
                    il.kind = ImportedLight::Point;
                    break;
            }
            il.position =
                glm::vec3(W * glm::vec4(l->mPosition.x, l->mPosition.y, l->mPosition.z, 1.0f));
            glm::vec3 d =
                glm::mat3(W) * glm::vec3(l->mDirection.x, l->mDirection.y, l->mDirection.z);
            if (glm::length(d) > 1e-8f) il.direction = glm::normalize(d);
            il.color      = {l->mColorDiffuse.r, l->mColorDiffuse.g, l->mColorDiffuse.b};
            il.innerAngle = l->mAngleInnerCone * 0.5f;
            il.outerAngle = l->mAngleOuterCone * 0.5f;
            il.size       = glm::vec2(l->mSize.x, l->mSize.y) * scale;
            out->lights.push_back(il);
        }
    }

    void Cameras() {
        for (uint32_t i = 0; i < scene->mNumCameras; ++i) {
            const aiCamera* c = scene->mCameras[i];
            const glm::mat4 W = NodeWorld(c->mName);
            ImportedCamera  ic;
            ic.name = c->mName.C_Str();
            ic.position =
                glm::vec3(W * glm::vec4(c->mPosition.x, c->mPosition.y, c->mPosition.z, 1.0f));
            const glm::vec3 look =
                glm::mat3(W) * glm::vec3(c->mLookAt.x, c->mLookAt.y, c->mLookAt.z);
            ic.target = ic.position +
                        (glm::length(look) > 1e-8f ? glm::normalize(look) : glm::vec3(0, 0, -1));
            const glm::vec3 up = glm::mat3(W) * glm::vec3(c->mUp.x, c->mUp.y, c->mUp.z);
            if (glm::length(up) > 1e-8f) ic.up = glm::normalize(up);
            const float aspect = c->mAspect > 0.0f ? c->mAspect : 16.0f / 9.0f;
            ic.fovY            = 2.0f * std::atan(std::tan(c->mHorizontalFOV) / aspect);
            out->cameras.push_back(ic);
        }
    }
};

float FileUnit(const aiScene* s) {
    if (!s->mMetaData) return 1.0f;
    double d = 0.0;
    float  f = 0.0f;
    // An FBX's unit, in centimetres.
    if (s->mMetaData->Get("UnitScaleFactor", d) && d > 0.0) return static_cast<float>(d * 0.01);
    if (s->mMetaData->Get("UnitScaleFactor", f) && f > 0.0f) return f * 0.01f;
    return 1.0f;
}

}  // namespace

bool ImportScene(const std::string& path, ImportedScene& out, std::string& why,
                 const SceneImportOptions& options) {
    SE_LOAD_SCOPE("scene import");
    std::error_code e;
    if (!fs::is_regular_file(path, e)) return why = "no file " + path, false;
    out                    = ImportedScene{};
    const Key         key  = KeyOf(path, options);
    const std::string copy = path + ".sescene";
    if (options.cache && LoadCopy(copy, key, out)) {
        out.fromCache = true;
        SE_LOG_INFO(
            "SceneImport: '{}' from its copy: {} meshes, {} materials, {} triangles, {} lights",
            path, out.meshes.size(), out.materials.size(), out.triangles, out.lights.size());
        return true;
    }
    out                    = ImportedScene{};
    const auto       start = std::chrono::steady_clock::now();
    Assimp::Importer importer;
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);
    const unsigned flags = aiProcess_Triangulate | aiProcess_GenSmoothNormals |
                           aiProcess_CalcTangentSpace | aiProcess_JoinIdenticalVertices |
                           aiProcess_SortByPType;
    const aiScene* scene = nullptr;
    {
        SE_LOAD_SCOPE("scene import: assimp");
        scene = importer.ReadFile(path, flags);
    }
    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
        return why = std::string("assimp: ") + importer.GetErrorString(), false;
    Build b;
    b.scene = scene, b.out = &out, b.dir = fs::path(path).parent_path();
    b.scale       = options.scale > 0.0f ? options.scale : FileUnit(scene);
    out.unitScale = b.scale;
    for (uint32_t i = 0; i < scene->mNumMaterials; ++i) b.Material(scene->mMaterials[i], options);
    b.Walk(scene->mRootNode, glm::mat4(1.0f));
    b.Lights();
    b.Cameras();
    if (out.meshes.empty()) return why = "no triangles in " + path, false;
    out.lo = glm::vec3(1e30f), out.hi = glm::vec3(-1e30f);
    for (const auto& m : out.meshes)
        for (const auto& p : m.positions)
            out.lo = glm::min(out.lo, p), out.hi = glm::max(out.hi, p);
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    SE_LOG_INFO(
        "SceneImport: '{}' through assimp in {:.1f} s: {} meshes, {} materials, {} triangles, {} "
        "lights, {} cameras, {} maps missing",
        path, secs, out.meshes.size(), out.materials.size(), out.triangles, out.lights.size(),
        out.cameras.size(), b.missingMaps);
    if (options.cache && !SaveCopy(copy, key, out))
        SE_LOG_WARN("SceneImport: could not keep the copy '{}'", copy);
    return true;
}

}  // namespace se
