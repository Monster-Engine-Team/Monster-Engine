#include "engine/renderer/ClusterScene.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/resources/SceneEmitters.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

namespace {

using Clock = std::chrono::steady_clock;

double Since(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

struct Item {
    uint32_t  mesh = 0;
    glm::vec3 center{0.0f};
    uint64_t  triangles = 0;
};

// Items [b, e) in runs of about `limit` triangles that lie together: halved along the longest side
// of their centres' box, at half the triangles, until a run is small enough (or one mesh).
void Split(std::vector<Item>& items, size_t b, size_t e, uint64_t limit,
           std::vector<std::pair<size_t, size_t>>& runs) {
    uint64_t total = 0;
    for (size_t i = b; i < e; ++i) total += items[i].triangles;
    if (e - b <= 1 || total <= limit) {
        runs.emplace_back(b, e);
        return;
    }
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (size_t i = b; i < e; ++i)
        lo = glm::min(lo, items[i].center), hi = glm::max(hi, items[i].center);
    const glm::vec3 size = hi - lo;
    const int       axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
    std::stable_sort(
        items.begin() + static_cast<std::ptrdiff_t>(b),
        items.begin() + static_cast<std::ptrdiff_t>(e),
        [axis](const Item& x, const Item& y) { return x.center[axis] < y.center[axis]; });
    uint64_t acc = 0;
    size_t   m   = b;
    while (m < e - 1 && acc + items[m].triangles <= total / 2) acc += items[m++].triangles;
    if (m == b) m = b + 1;
    Split(items, b, m, limit, runs);
    Split(items, m, e, limit, runs);
}

}  // namespace

ClusterScene::~ClusterScene() {
    Remove();
}

std::shared_ptr<Texture> ClusterScene::Tex(const std::string& path) {
    if (path.empty()) return nullptr;
    for (const auto& [p, t] : textures_)
        if (p == path) return t;
    auto t = Texture::Create(path);
    textures_.emplace_back(path, t);
    return t;
}

std::shared_ptr<TextureMaterial> ClusterScene::Look(const ImportedMaterial& m) {
    auto look    = std::make_shared<TextureMaterial>();
    look->Albedo = Tex(m.albedo);
    look->Normal = Tex(m.normal);
    if (look->Normal)
        look->NormalFormat =
            (look->Normal->GetChannels() == 2 ? 1 : 0) | (options_.normalGreenDown ? 2 : 0);
    look->BaseColor       = m.baseColor;
    look->RoughnessFactor = m.roughness;
    look->MetallicFactor  = m.metallic;
    look->Packed          = Tex(m.packed);
    look->AO              = Tex(m.occlusion);
    // Without an occlusion map the renderer would read the packed map's red as one: white instead.
    if (look->Packed && !look->AO) {
        if (!textures_.empty() && textures_.front().first == "<white>")
            look->AO = textures_.front().second;
        else {
            const uint8_t white[4] = {255, 255, 255, 255};
            auto          t = Texture::CreateFromMemory(white, 1, 1, 4, "cluster scene: white");
            textures_.insert(textures_.begin(), {"<white>", t});
            look->AO = t;
        }
    }
    look->Emissive      = Tex(m.emissive);
    float kind = 1.0f;
    for (const auto& [prefix, k] : options_.materialGlow)
        if (m.name.rfind(prefix, 0) == 0) {
            kind = k;
            break;
        }
    look->EmissiveColor = m.emissiveColor * m.emissiveStrength * options_.glow * kind;
    look->AlphaCutoff   = m.alphaCutoff;
    look->TwoSided      = m.twoSided;
    return look;
}

bool ClusterScene::Load(const std::string& path, const Options& options, std::string& why) {
    SE_LOAD_SCOPE("cluster scene");
    Remove();
    options_ = options;
    pieces_.clear(), looks_.clear();
    const auto start = Clock::now();
    if (!ImportScene(path, scene_, why, options.import)) return false;
    importSeconds_ = Since(start);

    // The materials' looks here (textures are made on this thread), the pieces on the workers.
    for (const ImportedMaterial& m : scene_.materials) looks_.push_back(Look(m));
    if (options.glowIsLamps)
        for (const SceneEmitter& e : FindEmitters(scene_))
            if (e.material >= 0 && e.material < static_cast<int>(looks_.size()) && looks_[static_cast<size_t>(e.material)])
                looks_[static_cast<size_t>(e.material)]->CastsShadows = false;

    std::vector<Item> items;
    items.reserve(scene_.meshes.size());
    for (uint32_t i = 0; i < scene_.meshes.size(); ++i) {
        const ImportedMesh& m = scene_.meshes[i];
        glm::vec3           lo(1e30f), hi(-1e30f);
        for (const glm::vec3& p : m.positions) lo = glm::min(lo, p), hi = glm::max(hi, p);
        items.push_back({i, 0.5f * (lo + hi), m.indices.size() / 3});
    }
    std::vector<std::pair<size_t, size_t>> runs;
    if (!items.empty())
        Split(items, 0, items.size(), std::max<uint64_t>(options.pieceTriangles, 1024), runs);
    pieces_.resize(runs.size());

    const auto buildStart = Clock::now();
    auto       build      = [this, &items, &runs](size_t p) {
        Piece&                            piece = pieces_[p];
        std::vector<uint32_t>             indices, materials;
        std::unordered_map<int, uint32_t> local;  // the scene's material: its number in the piece
        piece.lo = glm::vec3(1e30f), piece.hi = glm::vec3(-1e30f);
        for (size_t k = runs[p].first; k < runs[p].second; ++k) {
            const ImportedMesh& m    = scene_.meshes[items[k].mesh];
            const auto          base = static_cast<uint32_t>(piece.vertices.size());
            for (size_t i = 0; i < m.positions.size(); ++i) {
                ModelVertex v;
                v.Position         = m.positions[i];
                v.Normal           = m.normals[i];
                v.TexCoord         = m.uvs[i];
                const glm::vec4& t = m.tangents[i];
                if (t.x != 0.0f || t.y != 0.0f || t.z != 0.0f) {
                    v.Tangent   = glm::vec3(t);
                    v.Bitangent = glm::cross(v.Normal, v.Tangent) * t.w;
                }
                piece.vertices.push_back(v);
                piece.lo = glm::min(piece.lo, v.Position),
                piece.hi = glm::max(piece.hi, v.Position);
            }
            auto it = local.find(m.material);
            if (it == local.end()) {
                it = local.emplace(m.material, static_cast<uint32_t>(piece.materials.size())).first;
                piece.materials.push_back(m.material);
            }
            for (uint32_t i : m.indices) indices.push_back(base + i);
            materials.insert(materials.end(), m.indices.size() / 3, it->second);
        }
        piece.triangles = indices.size() / 3;
        if (indices.empty()) return;
        ClusterMeshInput in;
        in.Positions      = &piece.vertices[0].Position.x;
        in.VertexCount    = piece.vertices.size();
        in.PositionStride = sizeof(ModelVertex);
        in.Normals        = &piece.vertices[0].Normal.x;
        in.NormalStride   = sizeof(ModelVertex);
        in.UVs            = &piece.vertices[0].TexCoord.x;
        in.UVStride       = sizeof(ModelVertex);
        in.Indices        = indices.data();
        in.IndexCount     = indices.size();
        in.Materials      = materials.data();
        const auto t0     = Clock::now();
        piece.mesh        = ClusterMesh::Build(in);
        piece.seconds     = Since(t0);
    };
    // The biggest first: they take longest.
    std::vector<size_t> order(pieces_.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::vector<uint64_t> size(pieces_.size(), 0);
    for (size_t p = 0; p < runs.size(); ++p)
        for (size_t k = runs[p].first; k < runs[p].second; ++k) size[p] += items[k].triangles;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return size[a] > size[b]; });
    {
        SE_LOAD_SCOPE("cluster scene: pieces");
        std::vector<std::future<void>> jobs;
        jobs.reserve(order.size());
        for (size_t p : order) jobs.push_back(LoadJobs().Submit([&build, p] { build(p); }));
        for (auto& j : jobs) j.get();
    }
    buildSeconds_ = Since(buildStart);
    for (Piece& p : pieces_)
        for (int m : p.materials)
            p.looks.push_back(m >= 0 && m < static_cast<int>(looks_.size())
                                  ? looks_[static_cast<size_t>(m)]
                                  : nullptr);
    pieces_.erase(std::remove_if(pieces_.begin(), pieces_.end(),
                                 [](const Piece& p) { return p.mesh.Empty(); }),
                  pieces_.end());

    const Piece* slowest = nullptr;
    for (const Piece& p : pieces_)
        if (!slowest || p.seconds > slowest->seconds) slowest = &p;
    if (slowest)
        SE_LOG_INFO("ClusterScene: slowest piece {:.1f} s, {} triangles, {} vertices", slowest->seconds,
                    slowest->triangles, slowest->vertices.size());

    // The meshes are in the pieces now.
    scene_.meshes.clear();
    scene_.meshes.shrink_to_fit();
    SE_LOG_INFO(
        "ClusterScene: '{}': {} triangles in {} pieces; import {:.1f} s{}, clusters {:.1f} s", path,
        scene_.triangles, pieces_.size(), importSeconds_, scene_.fromCache ? " (its copy)" : "",
        buildSeconds_);
    if (pieces_.empty()) return why = "nothing to draw in " + path, false;
    return true;
}

void ClusterScene::Place(ClusterRenderer& r, const std::shared_ptr<Material>& shading,
                         const glm::mat4& world, bool castsShadows) {
    if (!handedTo_) {
        handedTo_ = &r;
        for (Piece& p : pieces_) {
            p.id       = r.Add(p.vertices.data(), p.vertices.size(), p.mesh, {shading}, p.looks);
            p.vertices = {}, p.mesh = ClusterMesh{};
        }
    }
    if (handedTo_ != &r) return;
    for (const Piece& p : pieces_)
        if (p.id >= 0) r.Place(p.id, world, castsShadows);
}

void ClusterScene::Remove() {
    if (!handedTo_) return;
    std::vector<int> ids;
    for (Piece& p : pieces_)
        if (p.id >= 0) ids.push_back(p.id), p.id = -1;
    handedTo_->Remove(ids);
    handedTo_ = nullptr;
}

}  // namespace se
