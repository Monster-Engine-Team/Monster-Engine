#include "engine/renderer/VoxelRecord.h"

#include <algorithm>
#include <cmath>

#include <gtc/packing.hpp>

#include "engine/renderer/LeafVoxels.h"

namespace se {
namespace {

enum Kind : uint32_t { kLeaves = 0, kBox = 1, kCube = 2 };

constexpr float kPi          = 3.14159265f;
constexpr float kPlaceSteps  = 8191.0f;  // 13 bits an axis: 10 in the first word, the upper 3 above the bones
constexpr float kNormalSteps = 4095.0f;  // 12 bits
constexpr float kBoxSteps    = 65535.0f;
// The largest of a cover's six numbers: 2 to the power of (byte - 160) / 8, so 2^-20 to 2^11.9.
constexpr float kScaleSteps = 8.0f, kScaleZero = 160.0f;

uint32_t Steps(float x, float steps) { return static_cast<uint32_t>(std::clamp(x, 0.0f, 1.0f) * steps + 0.5f); }
uint32_t Signed(float x) { return static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(x, -1.0f, 1.0f) * 127.0f))) & 0xFFu; }
float    FromSigned(uint32_t byte) { return static_cast<float>(static_cast<int8_t>(byte)) / 127.0f; }
float    Turned(float x) { return x < 0.0f ? -1.0f : 1.0f; }

// A direction on an octahedron laid flat.
uint32_t PackNormal(const glm::vec3& n) {
    glm::vec2 p = glm::vec2(n) / std::max(std::abs(n.x) + std::abs(n.y) + std::abs(n.z), 1e-12f);
    if (n.z < 0.0f) p = {(1.0f - std::abs(p.y)) * Turned(p.x), (1.0f - std::abs(p.x)) * Turned(p.y)};
    return Steps(0.5f * p.x + 0.5f, kNormalSteps) | Steps(0.5f * p.y + 0.5f, kNormalSteps) << 12;
}

glm::vec3 UnpackNormal(uint32_t word) {
    const glm::vec2 p = 2.0f * glm::vec2(word & 0xFFFu, word >> 12 & 0xFFFu) / kNormalSteps - 1.0f;
    glm::vec3       n(p, 1.0f - std::abs(p.x) - std::abs(p.y));
    const float     under = std::max(-n.z, 0.0f);
    n.x -= under * Turned(n.x), n.y -= under * Turned(n.y);
    return glm::normalize(n);
}

// The direction across the normal that a tangent's angle is counted from.
glm::vec3 Across(const glm::vec3& n) {
    return glm::normalize(std::abs(n.z) < 0.9f ? glm::vec3(n.y, -n.x, 0.0f) : glm::vec3(0.0f, n.z, -n.y));
}

void PackCover(const glm::uvec4& cover, uint32_t& kind, uint32_t& w4, uint32_t& w5) {
    const glm::vec2 a = glm::unpackHalf2x16(cover.x), b = glm::unpackHalf2x16(cover.y), c = glm::unpackHalf2x16(cover.z);
    float           together = glm::unpackHalf2x16(cover.w).y;
    kind                     = together >= 2.0f ? kCube : kLeaves;
    if (kind == kCube) together -= 2.0f;
    const float    most  = std::max({a.x, a.y, b.x, std::abs(b.y), std::abs(c.x), std::abs(c.y), 1e-6f});
    const uint32_t power = static_cast<uint32_t>(std::clamp(std::ceil(std::log2(most) * kScaleSteps + kScaleZero), 0.0f, 255.0f));
    const float    scale = std::exp2((static_cast<float>(power) - kScaleZero) / kScaleSteps);
    w4 = Steps(a.x / scale, 255.0f) | Steps(a.y / scale, 255.0f) << 8 | Steps(b.x / scale, 255.0f) << 16 | power << 24;
    w5 = Signed(b.y / scale) | Signed(c.x / scale) << 8 | Signed(c.y / scale) << 16 | Steps(together, 255.0f) << 24;
}

glm::uvec4 UnpackCover(uint32_t kind, uint32_t w4, uint32_t w5, float cell) {
    const float scale    = std::exp2((static_cast<float>(w4 >> 24) - kScaleZero) / kScaleSteps);
    const auto  part     = [&](int shift) { return scale * static_cast<float>(w4 >> shift & 0xFFu) / 255.0f; };
    const auto  mixed    = [&](int shift) { return scale * FromSigned(w5 >> shift & 0xFFu); };
    const float cover[6] = {part(0), part(8), part(16), mixed(0), mixed(8), mixed(16)};
    return LeafVoxels::PackCover(cover, cell, static_cast<float>(w5 >> 24) / 255.0f + (kind == kCube ? 2.0f : 0.0f));
}

}  // namespace

VoxelRecord::Words VoxelRecord::Pack(const glm::vec4& bounds, float cell) const {
    const glm::vec3 at = 0.5f * (Position - glm::vec3(bounds)) / std::max(bounds.w, 1e-12f) + 0.5f;
    Words           w{};
    uint32_t        kind = kBox;
    glm::vec3       half;
    if (LeafVoxels::IsBox(Cover, half)) {
        if (Cover.z == 1u) {
            // The usual 13-bit centre selects a block of the wood grid. Retain the low bits
            // as well so the same face is decoded identically in different cluster bounds.
            const float step = LeafVoxels::WoodStep(cell);
            const auto pack = [](glm::vec3 v) {
                const glm::uvec3 q = glm::uvec3(glm::ivec3(glm::round(v))) & 1023u;
                return q.x | (q.y << 10) | (q.z << 20);
            };
            w[4] = pack(Position / step);
            w[5] = pack(half / step - 1.0f) | 0x80000000u;
        } else {
            half /= std::max(cell, 1e-12f);
            w[4] = Steps(half.x, kBoxSteps) | Steps(half.y, kBoxSteps) << 16;
            w[5] = Steps(half.z, kBoxSteps);
        }
    } else {
        PackCover(Cover, kind, w[4], w[5]);
    }
    const glm::uvec3 to(Steps(at.x, kPlaceSteps), Steps(at.y, kPlaceSteps), Steps(at.z, kPlaceSteps));
    w[0]               = (to.x & 1023u) | (to.y & 1023u) << 10 | (to.z & 1023u) << 20 | kind << 30;
    w[1]               = PackNormal(Normal);
    const glm::vec3 n  = UnpackNormal(w[1]), from = Across(n);
    const float     turn = std::atan2(glm::dot(Tangent, glm::cross(n, from)), glm::dot(Tangent, from)) / (2.0f * kPi);
    w[1] |= (static_cast<uint32_t>(std::lround((turn + 1.0f) * 256.0f)) & 0xFFu) << 24;
    w[2] = glm::packHalf2x16(TexCoord);
    w[3] = (Bones & 0x3FFFFFu) | (Side < 0.0f ? 1u << 22 : 0u) | (to.x >> 10) << 23 | (to.y >> 10) << 26 | (to.z >> 10) << 29;
    return w;
}

glm::vec3 VoxelRecord::PositionOf(const uint32_t* words, const glm::vec4& bounds) {
    const uint32_t  low = words[0], high = words[3] >> 23;
    const glm::vec3 at((low & 1023u) | (high & 7u) << 10, (low >> 10 & 1023u) | (high >> 3 & 7u) << 10, (low >> 20 & 1023u) | (high >> 6) << 10);
    return glm::vec3(bounds) + bounds.w * (2.0f * at / kPlaceSteps - 1.0f);
}

VoxelRecord VoxelRecord::Unpack(const uint32_t* words, const glm::vec4& bounds, float cell) {
    VoxelRecord    r;
    const uint32_t kind = words[0] >> 30;
    r.Position          = PositionOf(words, bounds);
    r.Normal            = UnpackNormal(words[1]);
    const glm::vec3 from = Across(r.Normal);
    const float     turn = 2.0f * kPi * static_cast<float>(words[1] >> 24) / 256.0f;
    r.Tangent            = std::cos(turn) * from + std::sin(turn) * glm::cross(r.Normal, from);
    r.TexCoord           = glm::unpackHalf2x16(words[2]);
    r.Bones              = BonesOf(words);
    r.Side               = (words[3] >> 22 & 1u) != 0u ? -1.0f : 1.0f;
    if (kind == kBox && (words[5] >> 31)) {
        const float step = LeafVoxels::WoodStep(cell);
        const auto bits = [](uint32_t w) { return glm::vec3(w & 1023u, (w >> 10) & 1023u, (w >> 20) & 1023u); };
        const glm::vec3 low = bits(words[4]);
        r.Position = step * (low + 1024.0f * glm::round((r.Position / step - low) / 1024.0f));
        r.Cover = LeafVoxels::PackBox(step * (bits(words[5]) + 1.0f));
        r.Cover.z = 1u;
    } else if (kind == kBox) r.Cover = LeafVoxels::PackBox(cell * glm::vec3(words[4] & 0xFFFFu, words[4] >> 16, words[5] & 0xFFFFu) / kBoxSteps);
    else r.Cover = UnpackCover(kind, words[4], words[5], cell);
    return r;
}

}  // namespace se
