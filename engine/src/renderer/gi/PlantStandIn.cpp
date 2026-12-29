#include "engine/renderer/gi/PlantStandIn.h"

#include <algorithm>
#include <cmath>
#include <random>

#include <stb_image.h>

#include "engine/core/LoadProfile.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/VertexArray.h"

namespace se::gi {

namespace {

constexpr size_t   kFloats      = 8;       // of a source vertex
constexpr float    kDotSide     = 0.004f;  // m: far smaller than a voxel
constexpr uint32_t kIndicesADot = 6;       // one triangle to each side

glm::vec3 At(const std::vector<float>& v, uint32_t i) { return {v[i * kFloats], v[i * kFloats + 1], v[i * kFloats + 2]}; }
glm::vec2 UvAt(const std::vector<float>& v, uint32_t i) { return {v[i * kFloats + 6], v[i * kFloats + 7]}; }

// Two small triangles back to back. They lean along all three axes at once: each fills three of its voxel's six sides.
void PutDot(const glm::vec3& at, const glm::vec3& facing, std::vector<float>& vertices, std::vector<uint32_t>& indices) {
    const glm::vec3 along = glm::normalize(glm::cross(facing, glm::vec3(0.0f, 1.0f, 0.0f))) * kDotSide, across = glm::cross(facing, along);
    for (const float side : {1.0f, -1.0f})
        for (const glm::vec3& corner : {at + along, at - along, at + across}) {
            const glm::vec3 n = facing * side;
            indices.push_back(static_cast<uint32_t>(vertices.size() / 6));
            vertices.insert(vertices.end(), {corner.x, corner.y, corner.z, n.x, n.y, n.z});
        }
}

std::shared_ptr<VertexArray> DotMesh(const std::vector<glm::vec3>& points) {
    std::vector<float>    vertices;
    std::vector<uint32_t> indices;
    vertices.reserve(points.size() * kIndicesADot * 6);
    std::minstd_rand random(7);
    for (const glm::vec3& p : points) {
        const uint32_t  octant = random() >> 4;
        const glm::vec3 facing(octant & 1 ? 1.0f : -1.0f, octant & 2 ? 1.0f : -1.0f, octant & 4 ? 1.0f : -1.0f);
        PutDot(p, facing / std::sqrt(3.0f), vertices, indices);
    }
    auto vb = std::make_shared<VertexBuffer>(vertices.data(), static_cast<uint32_t>(vertices.size() * sizeof(float)));
    vb->SetLayout(BufferLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}}));
    auto mesh = std::make_shared<VertexArray>();
    mesh->AddVertexBuffer(vb);
    mesh->SetIndexBuffer(std::make_shared<IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size())));
    return mesh;
}

}  // namespace

LeafMask LeafMask::Read(const std::string& path) {
    LeafMask m;
    int      channels = 0;
    stbi_set_flip_vertically_on_load_thread(1);
    if (uint8_t* data = stbi_load(path.c_str(), &m.Width, &m.Height, &channels, 1)) {
        m.Alpha.assign(data, data + static_cast<size_t>(m.Width) * m.Height);
        stbi_image_free(data);
    }
    return m;
}

bool LeafMask::Leaf(const glm::vec2& uv) const {
    if (Alpha.empty()) return true;
    const glm::vec2 t = uv - glm::floor(uv);
    const int       x = std::min(static_cast<int>(t.x * Width), Width - 1), y = std::min(static_cast<int>(t.y * Height), Height - 1);
    return Alpha[static_cast<size_t>(y) * Width + x] >= 128;
}

size_t PlantStandIn::DotsFor(float leafArea, float voxel) { return static_cast<size_t>(std::ceil(leafArea / (3.0f * voxel * voxel))); }

uint32_t PlantStandIn::Part::IndicesAt(float voxel, float scale) const {
    const uint32_t all = Mesh && Mesh->GetIndexBuffer() ? Mesh->GetIndexBuffer()->GetCount() : 0;
    const bool     fine = voxel <= kSolidVoxel;
    if (LeafArea <= 0.0f) return fine ? all : 0;
    if (Solid && fine) return 0;
    return static_cast<uint32_t>(std::min<size_t>(DotsFor(LeafArea * scale * scale, voxel) * kIndicesADot, all));
}

std::vector<glm::vec3> PlantStandIn::Scatter(const std::vector<float>& vertices, const std::vector<uint32_t>& indices, const LeafMask& mask, float& area) {
    std::vector<float> upTo(indices.size() / 3);
    float              sum = 0.0f;
    for (size_t t = 0; t < upTo.size(); ++t) {
        const glm::vec3 a = At(vertices, indices[3 * t]), b = At(vertices, indices[3 * t + 1]), c = At(vertices, indices[3 * t + 2]);
        upTo[t] = sum += 0.5f * glm::length(glm::cross(b - a, c - a));
    }
    area = 0.0f;
    if (sum <= 0.0f) return {};
    // (Of a sheet a third of which is leaf, three tries a dot.)
    const size_t                          wanted = std::clamp<size_t>(DotsFor(sum, kFinest), 1024, kMostDots), most = wanted * 8;
    std::minstd_rand                      random(1);
    std::uniform_real_distribution<float> share(0.0f, 1.0f);
    std::vector<glm::vec3>                points;
    size_t                                tries = 0;
    while (points.size() < wanted && tries < most) {
        ++tries;
        const size_t t = std::min<size_t>(std::lower_bound(upTo.begin(), upTo.end(), share(random) * sum) - upTo.begin(), upTo.size() - 1);
        const float  r = std::sqrt(share(random)), s = share(random);
        const float  wa = 1.0f - r, wb = r * (1.0f - s), wc = r * s;
        const uint32_t a = indices[3 * t], b = indices[3 * t + 1], c = indices[3 * t + 2];
        if (mask.Leaf(wa * UvAt(vertices, a) + wb * UvAt(vertices, b) + wc * UvAt(vertices, c)))
            points.push_back(wa * At(vertices, a) + wb * At(vertices, b) + wc * At(vertices, c));
    }
    area = sum * static_cast<float>(points.size()) / static_cast<float>(tries);
    return points;
}

void PlantStandIn::AddDots(const Source& from, const LeafMask& mask, float sides, bool solid) {
    SE_LOAD_SCOPE("gi: plant stand-ins");
    float                        area   = 0.0f;
    const std::vector<glm::vec3> points = Scatter(from.Vertices, from.Indices, mask, area);
    if (points.empty()) return;
    parts_.push_back({DotMesh(points), from.Look, area * sides, solid});
}

void PlantStandIn::AddLeaves(const Source& leaves, const LeafMask& mask) { AddDots(leaves, mask, 1.0f, false); }
void PlantStandIn::AddTwigs(const Source& twigs) { AddDots(twigs, {}, 0.5f, false); }
void PlantStandIn::AddSolid(const Source& solid) { AddDots(solid, {}, 0.5f, true); }
void PlantStandIn::SetSolidMesh(const TextureMaterial* look, std::shared_ptr<VertexArray> mesh) {
    const auto dots = std::find_if(parts_.begin(), parts_.end(), [&](const Part& p) { return p.Solid && p.Look.get() == look; });
    if (dots != parts_.end()) parts_.push_back({std::move(mesh), dots->Look, 0.0f, true});
}

}  // namespace se::gi
