#include "ImpostorCard.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/Texture.h"

namespace lab {

namespace {

constexpr int   kSmallestPicture = 8;     // pixels a side: smaller levels would mix one view with the next
constexpr int   kSpread          = 8;     // texels the normals and depths go past the outline, for the filters that read across it
constexpr float kBarkRoughness   = 0.8f;  // where the tree's own is in a map
constexpr float kShadowPush      = 1.5f;  // texels a shadow starts behind the leaf that casts it

// Each empty texel the mean of its covered neighbours, kSpread times over.
void SpreadOut(AtlasPixels& atlas) {
    const int         n = atlas.size;
    std::vector<char> known(static_cast<size_t>(n) * n);
    for (size_t i = 0; i < known.size(); ++i) known[i] = atlas.colour[i * 4 + 3] > 0;
    std::vector<size_t> added;
    for (int pass = 0; pass < kSpread; ++pass) {
        added.clear();
        for (int y = 1; y + 1 < n; ++y)
            for (int x = 1; x + 1 < n; ++x) {
                const size_t at = static_cast<size_t>(y) * n + x;
                if (known[at]) continue;
                int sum[4] = {}, count = 0;
                for (const size_t from : {at - 1, at + 1, at - n, at + n}) {
                    if (!known[from]) continue;
                    for (int c = 0; c < 4; ++c) sum[c] += atlas.normalDepth[from * 4 + c];
                    ++count;
                }
                if (count == 0) continue;
                for (int c = 0; c < 4; ++c) atlas.normalDepth[at * 4 + c] = static_cast<uint8_t>(sum[c] / count);
                added.push_back(at);
            }
        for (const size_t at : added) known[at] = 1;
    }
}

int LastLevel(int frame) { return std::max(0, static_cast<int>(std::log2(static_cast<float>(frame) / kSmallestPicture))); }

std::shared_ptr<se::Texture> NormalsOf(const AtlasPixels& atlas) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas.size, atlas.size, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas.normalDepth.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    auto texture = std::make_shared<se::Texture>();
    texture->SetFromGLHandle(id, atlas.size, atlas.size, 4, "octahedral normals");
    return texture;
}

void StopAtLevel(const se::Texture& texture, int level) {
    glBindTexture(GL_TEXTURE_2D, texture.GetId());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
    glBindTexture(GL_TEXTURE_2D, 0);
}

uint32_t TableTexture(const StripTable& table) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, table.across, StripTable::kCells * StripTable::kCells, 0, GL_RGBA, GL_FLOAT, table.strips.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

}  // namespace

ImpostorCard::~ImpostorCard() {
    if (strips_) glDeleteTextures(1, &strips_);
}

void ImpostorCard::Make(const TreeModel& tree, const AtlasBaker& baker, const StripOptions& o) {
    grid_ = baker.Grid(), center_ = tree.center, radius_ = tree.radius;
    pixels_ = {baker.Read(AtlasBaker::kColour), baker.Read(AtlasBaker::kNormalDepth), baker.Pixels(), baker.FramePixels()};
    SpreadOut(pixels_);
    auto look             = std::make_shared<se::TextureMaterial>();
    look->Shading         = se::TextureMaterial::kShadingOctahedral;
    look->Albedo          = se::Texture::CreateCutoutFromPixels(pixels_.colour, pixels_.size, pixels_.size, o.cutoff, "octahedral colour", false);
    look->Normal          = NormalsOf(pixels_);
    look->AlphaCutoff     = o.cutoff;
    look->RoughnessFactor = kBarkRoughness;
    look->MetallicFactor  = 0.0f;
    for (const TreePart& part : tree.parts) look->Translucency = std::max(look->Translucency, part.look->Translucency);
    StopAtLevel(*look->Albedo, LastLevel(pixels_.frame));
    StopAtLevel(*look->Normal, LastLevel(pixels_.frame));
    look->ShadingParams[0] = glm::vec4(center_, baker.HalfWidth());
    look->ShadingParams[2] = glm::vec4(0.0f, 0.0f, kShadowPush * baker.TexelSize(), radius_);
    look_                  = look;
    Cut(o);
}

void ImpostorCard::Cut(const StripOptions& o) {
    if (!look_) return;
    const StripTable table = MeasureStrips(pixels_, grid_, o);
    if (strips_) glDeleteTextures(1, &strips_);
    strips_ = TableTexture(table);
    area_   = table.area;
    MakeMesh(table.across);
    look_->ShadingMap       = strips_;
    look_->ShadingParams[1] = glm::vec4(grid_.Side(), grid_.Shape() == Dome::Whole ? 1.0f : 0.0f, table.across, StripTable::kCells);
    look_->ShadingParams[2].x = static_cast<float>(o.blended);
    look_->ShadingParams[2].y = o.relief;
    look_->ShadingParams[3]   = glm::vec4(o.soft, o.relief > 0.0f ? o.steps : 0, o.miss, o.sharp);
    look_->ShadingParams[4].x = o.finer;
    look_->ShadingParams[4].y = o.fill;
}

// Each strip's four corners: its side, its edge and its number (octahedral.vert).
void ImpostorCard::MakeMesh(int strips) {
    using se::ShaderDataType;
    std::vector<float>    vertices;
    std::vector<uint32_t> indices;
    for (int k = 0; k < strips; ++k) {
        const uint32_t first = static_cast<uint32_t>(k) * 4;
        for (const glm::vec2 corner : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)})
            vertices.insert(vertices.end(), {corner.x, corner.y, static_cast<float>(k), 0.0f, 0.0f, 1.0f, corner.x, corner.y});
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(first + i);
    }
    auto buffer = std::make_shared<se::VertexBuffer>(vertices.data(), static_cast<uint32_t>(vertices.size() * sizeof(float)));
    buffer->SetLayout(se::BufferLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}, {ShaderDataType::Float2, "a_TexCoord"}}));
    mesh_ = std::make_shared<se::VertexArray>();
    mesh_->AddVertexBuffer(buffer);
    mesh_->SetIndexBuffer(std::make_shared<se::IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size())));
    mesh_->SetLocalBounds(center_ - radius_, center_ + radius_);  // (where the card can be, turned any way)
    mesh_->Unbind();
    triangles_ = strips * 2;
}

}  // namespace lab
