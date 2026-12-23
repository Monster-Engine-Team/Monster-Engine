#include "engine/lightbake/Reader.h"

#include <algorithm>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

namespace shader {
using namespace glm;
#include "shaders/shape.glsl"
}  // namespace shader

namespace {

vec4 Stored(const vec3& direction, float w = 1.0f) {
    return vec4(direction * 0.5f + 0.5f, w);
}
vec3 Direction(const vec4& stored) {
    return vec3(stored) * 2.0f - 1.0f;
}
vec3 Capped(const vec3& lean) {  // noise can make it longer than what is possible
    const float size = glm::length(lean);
    return size > 1.0f ? lean / size : lean;
}

// Goes down the slope of `error(x)` by trying each axis both ways, with steps that halve.
template <class Error>
vec3 Descend(vec3 x, float step, float least, const Error& error) {
    float best = error(x);
    while (step > least) {
        bool moved = false;
        for (int i = 0; i < 6; ++i) {
            vec3 other = x;
            other[i / 2] += i % 2 ? -step : step;
            const float e = error(other);
            if (e < best) best = e, x = other, moved = true;
        }
        if (!moved) step *= 0.5f;
    }
    return x;
}

}  // namespace

std::array<vec3, 3> LeanOf(const std::array<vec3, 9>& r) {
    std::array<vec3, 3> lean;
    for (int c = 0; c < 3; ++c) {
        // The mean over the sphere is r0 Y00, the mean direction r1 Y1 / 3: their ratio.
        const float mean = std::max(r[0][c] * 0.28209479f, 1e-20f);
        lean[c]          = Capped(vec3(r[3][c], r[1][c], r[2][c]) * (0.48860251f / 3.0f / mean));
    }
    return lean;
}

vec3 LumaLeanOf(const std::array<vec3, 9>& r) {
    const float mean = std::max(Luminance(r[0]) * 0.28209479f, 1e-20f);
    return Capped(vec3(Luminance(r[3]), Luminance(r[1]), Luminance(r[2])) * (0.48860251f / 3.0f / mean));
}

PackedTexel PackTexel(const Arriving& in, const vec3& own, Format format, Turn turn, Lean how, const Along* traced) {
    PackedTexel t;
    t.light = glm::max(in.light, vec3(0.0f));
    t.lean.fill(Stored(vec3(0.0f), 0.0f));
    if (format == Format::Flat || Luminance(in.radiance[0]) <= 0.0f) return t;

    // What is aimed at: the light along the tilted normals over that along `own`. `colour` 3 is the luminance.
    const Tilts& tilts = FitTilts();
    const glm::mat3   frame = FrameOf(own);
    const auto   aim   = [&](int colour, std::array<float, kFitTilts>& target, std::array<vec3, kFitTilts>& normal) {
        const auto one = [&](const vec3& light) { return std::max(colour < 3 ? light[colour] : Luminance(light), 0.0f); };
        const float at = std::max(one(traced ? in.light : LightAlong(in.radiance, own)), 1e-20f);
        for (int i = 0; i < kFitTilts; ++i) normal[i] = frame * tilts[i], target[i] = one(traced ? (*traced)[i] : LightAlong(in.radiance, normal[i])) / at;
    };
    std::array<float, kFitTilts> target;
    std::array<vec3, kFitTilts>  normal;

    if (format == Format::Ahd) {
        aim(3, target, normal);
        // For one direction the best share is known: a line through the targets.
        const auto shareOf = [&](const vec3& to, float& error) {
            float top = 0.0f, bottom = 0.0f;
            std::array<float, kFitTilts> turned;
            for (int i = 0; i < kFitTilts; ++i) {
                turned[i] = shader::TurnedAhd(to, 1.0f, own, normal[i]) - 1.0f;
                top += turned[i] * (target[i] - 1.0f), bottom += turned[i] * turned[i];
            }
            const float share = bottom > 0.0f ? glm::clamp(top / bottom, 0.0f, 1.0f) : 0.0f;
            error             = 0.0f;
            for (int i = 0; i < kFitTilts; ++i) {
                const float e = 1.0f + share * turned[i] - target[i];
                error += e * e;
            }
            return share;
        };
        const auto unit = [](const vec3& v) { return v / std::max(glm::length(v), 1e-6f); };
        const vec3 lean = LumaLeanOf(in.radiance);
        const vec3 to   = unit(Descend(glm::length(lean) > 1e-3f ? unit(lean) : own, 0.25f, 0.004f, [&](const vec3& v) {
            float error = 0.0f;
            shareOf(unit(v), error);
            return error;
        }));
        float error = 0.0f;
        t.lean[0]   = Stored(to, shareOf(to, error));
        return t;
    }

    const auto fitted = [&](int colour, const vec3& lean) {
        if (how == Lean::Projected) return lean;
        aim(colour, target, normal);
        return Capped(Descend(lean, 0.125f, 0.002f, [&](const vec3& v) {
            if (glm::dot(v, v) > 1.0f) return 1e30f;
            float       error = 0.0f;
            const float along = shader::Shape(v, own, static_cast<int>(turn)) + shader::kLeastShape;
            for (int i = 0; i < kFitTilts; ++i) {
                const float e = (shader::Shape(v, normal[i], static_cast<int>(turn)) + shader::kLeastShape) / along - target[i];
                error += e * e;
            }
            return error;
        }));
    };
    if (format == Format::LumaSh) {
        t.lean[0] = Stored(fitted(3, LumaLeanOf(in.radiance)));
        return t;
    }
    std::array<vec3, 3> lean = LeanOf(in.radiance);
    for (int c = 0; c < 3; ++c)
        if (in.radiance[0][c] > 0.0f) lean[c] = fitted(c, lean[c]);
    for (int axis = 0; axis < 3; ++axis) t.lean[axis] = Stored(vec3(lean[0][axis], lean[1][axis], lean[2][axis]));
    return t;
}

Packed Pack(const MapFile& file, Format format, Turn turn, Lean how, std::span<const Mesh> drawn) {
    Packed p;
    p.format = format, p.width = file.map.width, p.height = file.map.height;
    const size_t count = file.map.texels.size();
    p.light.assign(count, vec3(0.0f));
    for (int i = 0; i < LeanMaps(format); ++i) p.lean[i].assign(count, Stored(vec3(0.0f), 0.0f));
    Parallel(count, [&](size_t i) {
        if (!file.map.filled[i]) return;
        const PackedTexel t = PackTexel(file.map.texels[i], file.normal[i], format, turn, how);
        p.light[i]          = t.light;
        for (int k = 0; k < LeanMaps(format); ++k) p.lean[k][i] = t.lean[k];
    });
    p.vertices.resize(file.map.vertices.size());
    for (size_t m = 0; m < p.vertices.size() && m < drawn.size(); ++m) {
        const std::vector<Arriving>& from = file.map.vertices[m];
        p.vertices[m].resize(from.size());
        Parallel(from.size(), [&](size_t v) { p.vertices[m][v] = PackTexel(from[v], drawn[m].normal[v], format, turn, how); });
    }
    return p;
}

vec3 ReadTexel(const PackedTexel& t, Format format, const vec3& own, const vec3& n, Turn turn) {
    const int reading = static_cast<int>(turn);
    if (format == Format::Ahd) return t.light * shader::TurnedAhd(Direction(t.lean[0]), t.lean[0].w, own, n);
    if (format == Format::LumaSh) return t.light * shader::Turned(Direction(t.lean[0]), own, n, reading);
    if (format == Format::RgbSh) {
        const vec3 x = Direction(t.lean[0]), y = Direction(t.lean[1]), z = Direction(t.lean[2]);
        vec3       turned;
        for (int c = 0; c < 3; ++c) turned[c] = shader::Turned({x[c], y[c], z[c]}, own, n, reading);
        return t.light * turned;
    }
    return t.light;
}

vec3 Read(const Packed& map, const vec2& uv, const vec3& own, const vec3& n, Turn turn, Filter filter) {
    const Taps  taps = TapsAt(uv, map.width, map.height, filter);
    PackedTexel mixed;
    for (int i = 0; i < taps.count; ++i) {
        const size_t at = static_cast<size_t>(taps.y[i]) * map.width + taps.x[i];
        mixed.light += taps.weight[i] * map.light[at];
        for (int k = 0; k < LeanMaps(map.format); ++k) mixed.lean[k] += taps.weight[i] * map.lean[k][at];
    }
    return ReadTexel(mixed, map.format, own, n, turn);
}

}  // namespace se::bake
