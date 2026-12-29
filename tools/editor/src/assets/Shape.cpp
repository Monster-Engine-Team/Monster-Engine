#include "Shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <gtc/matrix_transform.hpp>
#include <gtc/quaternion.hpp>
#include <limits>

namespace mst {
namespace {

constexpr int   kSamples = 2;       // a side: four for each pixel of the picture
constexpr float kLens    = 0.268f;  // the tangent of half the view's angle: 30 degrees

float Linear(uint8_t value) {
    static const auto table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) t[i] = std::pow(static_cast<float>(i) / 255.0f, 2.2f);
        return t;
    }();
    return table[value];
}

uint8_t Display(float value) {
    static const auto table = [] {
        std::array<uint8_t, 1025> t{};
        for (int i = 0; i <= 1024; ++i)
            t[i] = static_cast<uint8_t>(
                std::lround(std::pow(static_cast<float>(i) / 1024.0f, 1.0f / 2.2f) * 255.0f));
        return t;
    }();
    return table[static_cast<size_t>(std::clamp(value, 0.0f, 1.0f) * 1024.0f)];
}

const uint8_t* Texel(const Pixels& map, const glm::vec2& uv) {
    const auto at = [](float t, int size) {
        return std::min(static_cast<int>((t - std::floor(t)) * static_cast<float>(size)), size - 1);
    };
    // (The models' v goes up; the picture's first row is its top.)
    const int x = at(uv.x, map.width), y = map.height - 1 - at(uv.y, map.height);
    return &map.rgba[(static_cast<size_t>(y) * map.width + x) * 4];
}

// Lit from over the camera's left shoulder, in a grey room: `n` and `v` are in the camera's space.
glm::vec3 Shade(const Surface& surface, const glm::vec3& base, float metallic, float roughness,
                glm::vec3 n, const glm::vec3& v) {
    static const glm::vec3 key = glm::normalize(glm::vec3(-0.45f, 0.75f, 0.6f));
    if (glm::dot(n, v) < 0.0f) n = -n;
    const float     lit  = std::max(glm::dot(n, key), 0.0f);
    const float     up   = n.y * 0.5f + 0.5f;
    const float     side = std::max(glm::dot(n, glm::vec3(0.8f, 0.1f, 0.3f)), 0.0f);
    const glm::vec3 diffuse =
        base * (1.0f - metallic) * (0.95f * lit + 0.16f + 0.26f * up + 0.12f * side);
    const glm::vec3 f0    = glm::mix(glm::vec3(0.04f), base, metallic);
    const float     edge  = std::pow(1.0f - std::max(glm::dot(n, v), 0.0f), 5.0f);
    const glm::vec3 shine = f0 + (glm::max(glm::vec3(1.0f - roughness), f0) - f0) * edge;

    const float     smooth = 1.0f - roughness;
    const float     power  = 4.0f + 400.0f * smooth * smooth * smooth;
    const float     spot   = std::pow(std::max(glm::dot(n, glm::normalize(key + v)), 0.0f), power);
    const glm::vec3 r      = glm::reflect(-v, n);
    const float     sky    = glm::smoothstep(-0.15f - roughness, 0.25f + roughness, r.y);
    const float     room   = glm::mix(0.10f, 0.75f, sky);
    return diffuse + shine * (room + spot * (0.4f + 2.5f * smooth)) + surface.glow;
}

struct Corner {
    glm::vec3 at{0.0f};  // in the picture; z is one over the distance
    glm::vec3 normal{0.0f};
    glm::vec2 uv{0.0f};
};

struct Canvas {
    int                    width, height;
    std::vector<float>     depth;  // one over the distance; 0 for nothing
    std::vector<glm::vec3> color;

    void Triangle(const Corner& a, const Corner& b, const Corner& c, const Surface& surface,
                  const glm::vec2& half) {
        const float area =
            (b.at.x - a.at.x) * (c.at.y - a.at.y) - (b.at.y - a.at.y) * (c.at.x - a.at.x);
        if (std::abs(area) < 1e-9f || !std::isfinite(area)) return;
        const auto low  = [](float p, float q, float r) { return std::min({p, q, r}); };
        const auto high = [](float p, float q, float r) { return std::max({p, q, r}); };
        const int  x0   = std::max(0, static_cast<int>(std::floor(low(a.at.x, b.at.x, c.at.x))));
        const int  y0   = std::max(0, static_cast<int>(std::floor(low(a.at.y, b.at.y, c.at.y))));
        const int  x1 =
            std::min(width - 1, static_cast<int>(std::ceil(high(a.at.x, b.at.x, c.at.x))));
        const int y1 =
            std::min(height - 1, static_cast<int>(std::ceil(high(a.at.y, b.at.y, c.at.y))));
        const float over = 1.0f / area;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                const float u =
                    ((b.at.x - px) * (c.at.y - py) - (b.at.y - py) * (c.at.x - px)) * over;
                const float v =
                    ((c.at.x - px) * (a.at.y - py) - (c.at.y - py) * (a.at.x - px)) * over;
                const float w = 1.0f - u - v;
                if (u < 0.0f || v < 0.0f || w < 0.0f) continue;
                const float  z    = u * a.at.z + v * b.at.z + w * c.at.z;
                const size_t here = static_cast<size_t>(y) * width + x;
                if (z <= depth[here]) continue;
                const glm::vec3 share = glm::vec3(u * a.at.z, v * b.at.z, w * c.at.z) / z;
                const glm::vec2 uv    = a.uv * share.x + b.uv * share.y + c.uv * share.z;
                glm::vec3       base  = surface.color;
                if (surface.colorMap) {
                    const uint8_t* t = Texel(*surface.colorMap, uv);
                    if (t[3] < 128) continue;  // (cut out: leaves, hair)
                    base = {Linear(t[0]), Linear(t[1]), Linear(t[2])};
                }
                const float     metallic  = surface.metallicMap
                                                ? Texel(*surface.metallicMap, uv)[0] / 255.0f
                                                : surface.metallic;
                const float     roughness = surface.roughnessMap
                                                ? Texel(*surface.roughnessMap, uv)[0] / 255.0f
                                                : surface.roughness;
                const glm::vec3 n = a.normal * share.x + b.normal * share.y + c.normal * share.z;
                const float     length = glm::length(n);
                const glm::vec3 eye(-(px / width * 2.0f - 1.0f) * half.x,
                                    (py / height * 2.0f - 1.0f) * half.y, 1.0f);
                depth[here] = z;
                color[here] =
                    Shade(surface, base, metallic, roughness,
                          length > 1e-9f ? n / length : glm::vec3(0, 0, 1), glm::normalize(eye));
            }
        }
    }
};

const se::AnimationClip* ClipOf(const Shape& shape, const ShapeView& view) {
    return !view.pose && view.clip >= 0 && view.clip < static_cast<int>(shape.clips.size())
               ? shape.clips[static_cast<size_t>(view.clip)].get()
               : nullptr;
}

// Each bone's place, or what it does to the vertices that hang on it: what se::Animator works out.
std::vector<glm::mat4> Pose(const Shape& shape, const ShapeView& view, bool skin) {
    const auto*            moves = ClipOf(shape, view);
    const float            time  = moves ? view.seconds * moves->GetTicksPerSecond() : 0.0f;
    const bool             posed = view.pose && view.pose->size() == shape.bones.size();
    std::vector<glm::mat4> world(shape.bones.size(), glm::mat4(1.0f));
    std::vector<char>      done(shape.bones.size(), 0);
    const auto             place = [&](auto& self, size_t i) -> const glm::mat4& {
        if (done[i]) return world[i];
        done[i]             = 1;
        const auto& bone    = shape.bones[i];
        glm::mat4   local   = posed ? (*view.pose)[i] : bone.LocalTransform;
        const auto* channel = moves ? moves->FindChannel(bone.Name) : nullptr;
        if (channel)
            local = glm::translate(glm::mat4(1.0f), channel->GetPosition(time)) *
                    glm::mat4_cast(channel->GetRotation(time)) *
                    glm::scale(glm::mat4(1.0f), channel->GetScale(time));
        const int parent = bone.ParentIndex;
        world[i]         = parent >= 0 && parent < static_cast<int>(world.size())
                                           ? self(self, static_cast<size_t>(parent)) * local
                                           : local;
        return world[i];
    };
    for (size_t i = 0; i < world.size(); ++i) place(place, i);
    if (skin)
        for (size_t i = 0; i < world.size(); ++i)
            world[i] = shape.rootInverse * world[i] * shape.bones[i].OffsetMatrix;
    return world;
}

struct Points {
    std::vector<glm::vec3> at, normal;
};

Points Place(const ShapePart& part, const std::vector<glm::mat4>& skin) {
    Points out;
    out.at.resize(part.vertices.size()), out.normal.resize(part.vertices.size());
    for (size_t i = 0; i < part.vertices.size(); ++i) {
        const auto& vertex = part.vertices[i];
        out.at[i] = vertex.Position, out.normal[i] = vertex.Normal;
        if (skin.empty()) continue;
        glm::mat4 all(0.0f);
        float     total = 0.0f;
        for (int k = 0; k < se::MAX_BONE_INFLUENCE; ++k) {
            const int bone = vertex.BoneIds[k];
            if (bone < 0 || bone >= static_cast<int>(skin.size())) continue;
            all += skin[static_cast<size_t>(bone)] * vertex.BoneWeights[k];
            total += vertex.BoneWeights[k];
        }
        if (total <= 0.0f) continue;
        out.at[i]     = glm::vec3(all * glm::vec4(vertex.Position, 1.0f));
        out.normal[i] = glm::mat3(all) * vertex.Normal;
    }
    return out;
}

// The bones as slim diamonds, each from its parent to itself.
ShapePart Bones(const Shape& shape, const ShapeView& view) {
    const auto  place = Pose(shape, view, false);
    const auto* moves = ClipOf(shape, view);
    const auto  moved = [&](int i) {
        return !moves || moves->FindChannel(shape.bones[static_cast<size_t>(i)].Name);
    };
    ShapePart  part;
    const auto face = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
        const glm::vec3 across = glm::cross(b - a, c - a);
        const float     length = glm::length(across);
        if (length < 1e-20f) return;
        for (const glm::vec3& p : {a, b, c}) {
            se::SkinnedVertex vertex;
            vertex.Position = p, vertex.Normal = across / length;
            part.indices.push_back(static_cast<uint32_t>(part.vertices.size()));
            part.vertices.push_back(vertex);
        }
    };
    for (size_t i = 0; i < shape.bones.size(); ++i) {
        const int parent = shape.bones[i].ParentIndex;
        if (parent < 0 || !moved(static_cast<int>(i)) || !moved(parent)) continue;
        // (The way from the ground to the hips is no bone.)
        const std::string& from = shape.bones[static_cast<size_t>(parent)].Name;
        if (from == "root" || from == "Root") continue;
        const glm::vec3 a(place[static_cast<size_t>(parent)][3]), b(place[i][3]);
        const float     length = glm::length(b - a);
        if (!(length > 1e-6f)) continue;
        const glm::vec3 along = (b - a) / length;
        const glm::vec3 x     = glm::normalize(
            glm::cross(along, std::abs(along.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
        const glm::vec3 y       = glm::cross(along, x);
        const glm::vec3 middle  = a + (b - a) * 0.18f;
        const float     wide    = length * 0.11f;
        const glm::vec3 ring[4] = {middle + x * wide, middle + y * wide, middle - x * wide,
                                   middle - y * wide};
        for (int k = 0; k < 4; ++k)
            face(a, ring[(k + 1) % 4], ring[k]), face(ring[k], ring[(k + 1) % 4], b);
    }
    return part;
}

// The shape's parts and their vertices as the view has them.
std::vector<std::pair<const ShapePart*, Points>> Placed(const Shape& shape, const ShapeView& view,
                                                        ShapePart& bones) {
    std::vector<std::pair<const ShapePart*, Points>> out;
    if (shape.parts.empty()) {
        bones = Bones(shape, view);
        out.emplace_back(&bones, Place(bones, {}));
        return out;
    }
    std::vector<glm::mat4> skin;
    if ((view.clip >= 0 || view.pose) && !shape.bones.empty()) skin = Pose(shape, view, true);
    for (const auto& part : shape.parts) out.emplace_back(&part, Place(part, skin));
    return out;
}

}  // namespace

Pixels Shrunk(Pixels from, int longest) {
    const int side = std::max(from.width, from.height);
    if (!from || side <= longest) return from;
    Pixels to;
    to.width  = std::max(1, static_cast<int>(static_cast<int64_t>(from.width) * longest / side));
    to.height = std::max(1, static_cast<int>(static_cast<int64_t>(from.height) * longest / side));
    to.rgba.resize(static_cast<size_t>(to.width) * to.height * 4);
    for (int y = 0; y < to.height; ++y) {
        const int y0 = static_cast<int>(static_cast<int64_t>(y) * from.height / to.height);
        const int y1 = std::max(
            y0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * from.height / to.height));
        for (int x = 0; x < to.width; ++x) {
            const int x0 = static_cast<int>(static_cast<int64_t>(x) * from.width / to.width);
            const int x1 = std::max(
                x0 + 1, static_cast<int>(static_cast<int64_t>(x + 1) * from.width / to.width));
            // The mean, each pixel counting as much as it is seen.
            uint64_t sum[3]{}, alpha = 0;
            for (int v = y0; v < y1; ++v)
                for (int u = x0; u < x1; ++u) {
                    const uint8_t* p = &from.rgba[(static_cast<size_t>(v) * from.width + u) * 4];
                    for (int c = 0; c < 3; ++c) sum[c] += static_cast<uint64_t>(p[c]) * p[3];
                    alpha += p[3];
                }
            uint8_t* out = &to.rgba[(static_cast<size_t>(y) * to.width + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = static_cast<uint8_t>(alpha ? sum[c] / alpha : 0);
            out[3] = static_cast<uint8_t>(alpha / (static_cast<uint64_t>(y1 - y0) * (x1 - x0)));
        }
    }
    return to;
}

Shape Ball(const Surface& surface) {
    constexpr int   kAround = 64, kDown = 32;
    constexpr float kPi = 3.14159265f;
    Shape           shape;
    ShapePart       part;
    for (int y = 0; y <= kDown; ++y)
        for (int x = 0; x <= kAround; ++x) {
            const float u = static_cast<float>(x) / kAround, v = static_cast<float>(y) / kDown;
            se::SkinnedVertex vertex;
            vertex.Normal   = {std::sin(v * kPi) * std::sin(u * 2 * kPi), std::cos(v * kPi),
                               std::sin(v * kPi) * std::cos(u * 2 * kPi)};
            vertex.Position = vertex.Normal;
            vertex.TexCoord = {u * 2.0f, 1.0f - v};
            part.vertices.push_back(vertex);
        }
    for (uint32_t y = 0; y < kDown; ++y)
        for (uint32_t x = 0; x < kAround; ++x) {
            const uint32_t a = y * (kAround + 1) + x, b = a + kAround + 1;
            part.indices.insert(part.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    shape.parts.push_back(std::move(part));
    shape.surfaces.push_back(surface);
    return shape;
}

Framing FrameOf(const Shape& shape, int clip) {
    ShapeView view;
    view.clip = clip;
    return FrameOf(shape, view);
}

glm::vec3 MiddleOf(const Shape& shape, const ShapeView& view) {
    glm::vec3 sum(0.0f);
    if (shape.bones.empty()) return sum;
    for (const auto& place : Pose(shape, view, false)) sum += glm::vec3(place[3]);
    sum /= static_cast<float>(shape.bones.size());
    return shape.parts.empty() ? sum : glm::vec3(shape.rootInverse * glm::vec4(sum, 1.0f));
}

// (Of a clip: all along it.)
Framing FrameOf(const Shape& shape, const ShapeView& view) {
    glm::vec3   low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
    const auto* moves  = ClipOf(shape, view);
    const float length = moves ? moves->GetDurationInSeconds() : 0.0f;
    const int   steps  = moves && length > 0.0f ? 8 : 1;
    for (int i = 0; i < steps; ++i) {
        ShapePart bones;
        ShapeView at = view;
        at.seconds   = length * static_cast<float>(i) / static_cast<float>(steps);
        for (const auto& [part, points] : Placed(shape, at, bones))
            for (const auto& p : points.at)
                if (std::isfinite(p.x + p.y + p.z))
                    low = glm::min(low, p), high = glm::max(high, p);
    }
    if (low.x > high.x) return {};
    return {(low + high) * 0.5f, std::max(glm::length(high - low) * 0.5f, 1e-6f)};
}

Pixels DrawShape(const Shape& shape, const Framing& framing, const ShapeView& view, int width,
                 int height, bool close) {
    Pixels picture;
    if (width < 1 || height < 1) return picture;
    ShapePart  bones;
    const auto placed = Placed(shape, view, bones);

    // Turned into the camera's space: x right, y up, z towards it.
    const float     yaw = glm::radians(view.yaw), pitch = glm::radians(view.pitch);
    const glm::vec3 back(std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                         std::cos(yaw) * std::cos(pitch));
    const glm::vec3 right(std::cos(yaw), 0.0f, -std::sin(yaw));
    const glm::mat3 turn = glm::transpose(glm::mat3(right, glm::cross(back, right), back));

    Canvas canvas{width * kSamples, height * kSamples, {}, {}};
    canvas.depth.assign(static_cast<size_t>(canvas.width) * canvas.height, 0.0f);
    canvas.color.assign(canvas.depth.size(), glm::vec3(0.0f));
    const float     aspect = static_cast<float>(width) / static_cast<float>(height);
    const glm::vec2 lens = kLens * glm::vec2(std::max(aspect, 1.0f), std::max(1.0f / aspect, 1.0f));

    glm::vec3 center   = turn * framing.center;
    float     distance = framing.radius / std::sin(std::atan(kLens)) * 1.02f;
    if (close) {
        glm::vec3 low(std::numeric_limits<float>::max()),
            high(std::numeric_limits<float>::lowest());
        for (const auto& [part, points] : placed)
            for (const auto& p : points.at) {
                const glm::vec3 q = turn * p;
                if (std::isfinite(q.x + q.y + q.z))
                    low = glm::min(low, q), high = glm::max(high, q);
            }
        if (low.x <= high.x) center = (low + high) * 0.5f, distance = 0.0f;
        for (const auto& [part, points] : placed)
            for (const auto& p : points.at) {
                const glm::vec3 q = turn * p - center;
                if (std::isfinite(q.x + q.y + q.z))
                    distance = std::max({distance, std::abs(q.x) / lens.x * 1.06f + q.z,
                                         std::abs(q.y) / lens.y * 1.06f + q.z});
            }
    }
    const glm::vec2     half = lens / std::max(view.zoom, 0.05f);
    const Surface       plain, bone{{0.75f, 0.42f, 0.10f}, glm::vec3(0.0f), 0.0f, 0.6f, {}, {}, {}};
    std::vector<Corner> corners;
    for (const auto& [part, points] : placed) {
        const bool known =
            part->surface >= 0 && part->surface < static_cast<int>(shape.surfaces.size());
        const Surface& surface = part == &bones ? bone
                                 : known        ? shape.surfaces[static_cast<size_t>(part->surface)]
                                                : plain;
        corners.resize(points.at.size());
        for (size_t i = 0; i < corners.size(); ++i) {
            const glm::vec3 p    = turn * points.at[i] - center;
            const float     away = distance - p.z;
            Corner&         c    = corners[i];
            c.at     = {(p.x / (away * half.x) * 0.5f + 0.5f) * static_cast<float>(canvas.width),
                        (0.5f - p.y / (away * half.y) * 0.5f) * static_cast<float>(canvas.height),
                    away > 0.0f ? 1.0f / away : -1.0f};
            c.normal = turn * points.normal[i];
            c.uv     = part->vertices[i].TexCoord;
        }
        for (size_t i = 0; i + 2 < part->indices.size(); i += 3) {
            const uint32_t a = part->indices[i], b = part->indices[i + 1], c = part->indices[i + 2];
            if (a >= corners.size() || b >= corners.size() || c >= corners.size()) continue;
            if (corners[a].at.z <= 0 || corners[b].at.z <= 0 || corners[c].at.z <= 0) continue;
            canvas.Triangle(corners[a], corners[b], corners[c], surface, half);
        }
    }

    picture.width = width, picture.height = height;
    picture.rgba.assign(static_cast<size_t>(width) * height * 4, 0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            glm::vec3 sum(0.0f);
            int       hits = 0;
            for (int v = 0; v < kSamples; ++v)
                for (int u = 0; u < kSamples; ++u) {
                    const size_t from =
                        static_cast<size_t>(y * kSamples + v) * canvas.width + x * kSamples + u;
                    if (canvas.depth[from] <= 0.0f) continue;
                    sum += glm::min(canvas.color[from], glm::vec3(1.0f)), ++hits;
                }
            if (!hits) continue;
            uint8_t* out = &picture.rgba[(static_cast<size_t>(y) * width + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = Display(sum[c] / static_cast<float>(hits));
            out[3] = static_cast<uint8_t>(hits * 255 / (kSamples * kSamples));
        }
    return picture;
}

}  // namespace mst
