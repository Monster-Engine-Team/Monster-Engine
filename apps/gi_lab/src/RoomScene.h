#pragma once
// The two rooms as the GPU sees them. Every flat surface is a face with its own grid of texels: the room's walls
// cut where the partition stands, so that no texel lies in both rooms, and the six sides of each box.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <glm.hpp>
#include <vector>

#include "StressScene.h"

namespace room {

constexpr int kBoxes = lab::StressScene::kParts + 1;  // the last one moves
constexpr int kBalls = 7, kRoomFaces = 11, kFaces = kRoomFaces + 6 * kBoxes, kPaints = 8;
constexpr int kTile = 8;  // texels a side: a block of the last cascade

enum Paint { kWalls, kCeiling, kFloor, kAccent, kBoxPaint, kStone, kTable };

// As the shaders' uniform block (std140).
struct Block {
    glm::vec4  lo[kBoxes], hi[kBoxes];
    glm::vec4  ball[kBalls], ballMat[kBalls];  // centre and radius; colour and roughness (below 0: metal)
    glm::vec4  faceO[kFaces];                  // its corner; the axis it stands across, + 3 if it looks up that axis
    glm::vec4  faceS[kFaces];                  // its size and its texels, along the next axis and the one after
    glm::ivec4 faceI[kFaces];                  // its first tile, its paint
    glm::vec4  paint[kPaints];                 // colour and roughness (0: matt)
    glm::vec4  light, lightColour;             // corner x and z, side; colour times radiance
    glm::ivec4 count;                          // texels a unit, tiles, frame
    glm::vec4  glow[kPaints];                  // the light a paint sends by itself
    glm::vec4  torch, torchWay, torchLight;    // where it is held, where it points, its light at 1 away
};

struct Look {
    glm::vec3 Light{1.0f, 0.86f, 0.70f}, Walls{0.78f, 0.76f, 0.72f}, Box{0.63f, 0.065f, 0.05f}, Balls{0.80f, 0.80f, 0.80f};
};

struct Scene {
    float     Opening = 1.0f, Phase = 0.0f;
    int       Texels  = 128;  // a unit: a room's side
    glm::vec2 LampAt{0.25f, 0.5f};  // its middle, on the first room's ceiling
    float     LampShare = 1.0f, Glow = 0.0f, Torch = 0.0f;  // of the lamp's full light; the moving box's own; the torch's
    glm::vec3 TorchAt{0.0f}, TorchWay{0.0f, 0.0f, -1.0f};
    Look      Colours;
    Block     Data{};
    std::vector<uint32_t> Tiles;  // face, then the tile's column and row

    static constexpr float kPower = 100.0f, kLightSide = 0.164f;

    void Place() {
        lab::StressScene parts;
        parts.Place(Opening);
        for (int i = 0; i < lab::StressScene::kParts; ++i) SetBox(i, parts.bounds[2 * i], parts.bounds[2 * i + 1]);
        const glm::vec3 mid(0.24f + 0.12f * std::cos(Phase), 0.0625f, 0.62f + 0.09f * std::sin(Phase));
        SetBox(kBoxes - 1, mid - 0.0625f, mid + 0.0625f);

        constexpr float r = 0.055f;
        const glm::vec4 places[kBalls] = {{0.14f, r, 0.085f, r}, {0.30f, r, 0.085f, r}, {0.59f, r, 0.085f, r}, {0.74f, r, 0.085f, r}, {0.89f, r, 0.085f, r}, {0.14f, 0.26f + 0.038f, 0.27f, 0.038f}, {0.30f, 0.26f + 0.032f, 0.31f, 0.032f}};
        const glm::vec4 looks[kBalls]  = {{0.95f, 0.93f, 0.88f, -0.05f}, {Colours.Balls, 0.20f}, {1.00f, 0.71f, 0.29f, -0.25f}, {Colours.Balls, 0.45f}, {0.95f, 0.64f, 0.54f, -0.40f}, {1.00f, 0.71f, 0.29f, -0.15f}, {0.05f, 0.16f, 0.32f, 0.10f}};
        std::copy_n(places, kBalls, Data.ball), std::copy_n(looks, kBalls, Data.ballMat);

        Data.light       = {LampAt.x - 0.5f * kLightSide, LampAt.y - 0.5f * kLightSide, kLightSide, 0.0f};
        Data.lightColour = glm::vec4(Colours.Light * kPower * LampShare, 0.0f);
        Data.glow[kBoxPaint] = {glm::vec3(1.0f, 0.32f, 0.08f) * Glow, 0.0f};
        Data.torch = glm::vec4(Torch > 0.0f ? TorchAt : glm::vec3(0.0f), 0.0f), Data.torchWay = glm::vec4(Torch > 0.0f ? TorchWay : glm::vec3(0.0f), 0.0f), Data.torchLight = {glm::vec3(1.0f, 0.94f, 0.84f) * Torch, 0.0f};
        Data.paint[kWalls]    = {Colours.Walls, 0.0f};
        Data.paint[kCeiling]  = {0.82f, 0.81f, 0.79f, 0.0f};
        Data.paint[kFloor]    = {0.40f, 0.25f, 0.135f, 0.32f};
        Data.paint[kAccent]   = {0.13f, 0.29f, 0.31f, 0.0f};
        Data.paint[kBoxPaint] = {Colours.Box, 0.35f};
        Data.paint[kStone]    = {0.52f, 0.49f, 0.45f, 0.0f};
        Data.paint[kTable]    = {0.23f, 0.12f, 0.06f, 0.28f};
        Faces();
    }

    // Splits every face that can be seen in tiles: again only when the texels change size. Where the door and the
    // moving box stand does not matter.
    void Layout() {
        const float opening = Opening;
        Opening = 0.5f;
        Place();
        Tiles.clear();
        for (int f = 0; f < kFaces; ++f) {
            first_[f] = static_cast<int>(Tiles.size());
            const auto side = [&](float length) { return std::max(kTile, kTile * static_cast<int>(std::lround(length * static_cast<float>(Texels) / kTile))); };
            const glm::vec4& s = Data.faceS[f];
            texels_[f] = {side(s.x), side(f == Shutter(0) || f == Shutter(1) ? s.y : s.y)};
            if (f == Shutter(0) || f == Shutter(1)) texels_[f].x = side(0.52f);  // (it may come all the way down)
            if (Hidden(f)) continue;
            for (int y = 0; y < texels_[f].y / kTile; ++y)
                for (int x = 0; x < texels_[f].x / kTile; ++x) Tiles.push_back(static_cast<uint32_t>(f | x << 8 | y << 16));
        }
        Opening = opening;
        Place();
    }

    float Distance(glm::vec3 p) const {  // from the eye to the nearest thing that stands in the room
        float t = 1e9f;
        for (int i = 0; i < kBoxes; ++i) t = std::min(t, glm::distance(p, glm::clamp(p, glm::vec3(Data.lo[i]), glm::vec3(Data.hi[i]))));
        for (const auto& b : Data.ball) t = std::min(t, glm::distance(p, glm::vec3(b)) - b.w);
        return t;
    }

   private:
    int        first_[kFaces]{};
    glm::ivec2 texels_[kFaces]{};

    static int Shutter(int side) { return kRoomFaces + 6 * 3 + side; }

    void SetBox(int i, glm::vec3 lo, glm::vec3 hi) {
        if (glm::any(glm::lessThanEqual(hi - lo, glm::vec3(1e-5f)))) lo = hi = glm::vec3(4.0f);  // (the door is open: out of reach)
        Data.lo[i] = glm::vec4(lo, 0.0f), Data.hi[i] = glm::vec4(hi, 0.0f);
    }

    void Set(int f, int axis, bool up, glm::vec3 corner, glm::vec3 size, int paint) {
        Data.faceO[f] = glm::vec4(corner, static_cast<float>(axis + (up ? 3 : 0)));
        Data.faceS[f] = {size[(axis + 1) % 3], size[(axis + 2) % 3], static_cast<float>(texels_[f].x), static_cast<float>(texels_[f].y)};
        Data.faceI[f] = {first_[f], paint, 0, 0};
    }

    void Faces() {
        constexpr float a = 0.49f, b = 0.51f;
        const glm::vec3 half(a, 1.0f, 1.0f), whole(1.0f);
        for (int r = 0; r < 2; ++r) {
            const float x = r ? b : 0.0f;
            Set(0 + r, 1, false, {x, 1.0f, 0.0f}, half, kCeiling);
            Set(2 + r, 1, true, {x, 0.0f, 0.0f}, half, kFloor);
            Set(4 + r, 2, true, {x, 0.0f, 0.0f}, half, kWalls);
            Set(6 + r, 2, false, {x, 0.0f, 1.0f}, half, kWalls);
        }
        Set(8, 0, true, {0.0f, 0.0f, 0.0f}, whole, kWalls);
        Set(9, 0, false, {1.0f, 0.0f, 0.0f}, whole, kAccent);
        Set(10, 1, true, {a, 0.0f, 0.36f}, {b - a, 1.0f, 0.28f}, kFloor);
        for (int i = 0; i < kBoxes; ++i)
            for (int k = 0; k < 6; ++k) {
                const int       axis = k / 2;
                const glm::vec3 lo(Data.lo[i]), hi(Data.hi[i]);
                glm::vec3       corner = lo;
                if (k & 1) corner[axis] = hi[axis];
                Set(kRoomFaces + 6 * i + k, axis, k & 1, corner, glm::max(hi - lo, glm::vec3(1e-4f)), i < 4 || i == 10 ? kWalls : i < 7 ? kStone : i < 10 ? kTable : kBoxPaint);
            }
    }

    // Whether a face lies on something else, or on the room's own wall, all over (the door does not count: it moves).
    bool Hidden(int f) const {
        if (f < kRoomFaces) return false;
        const int axis = static_cast<int>(Data.faceO[f].w) % 3, own = (f - kRoomFaces) / 6;
        for (int i = 0; i < 81; ++i) {
            glm::vec3 p(Data.faceO[f]);
            p[(axis + 1) % 3] += Data.faceS[f].x * (static_cast<float>(i % 9) + 0.5f) / 9.0f;
            p[(axis + 2) % 3] += Data.faceS[f].y * (static_cast<float>(i / 9) + 0.5f) / 9.0f;
            p[axis] += Data.faceO[f].w > 2.5f ? 1e-4f : -1e-4f;
            bool free = glm::all(glm::greaterThan(p, glm::vec3(0.0f))) && glm::all(glm::lessThan(p, glm::vec3(1.0f)));
            for (int b = 0; b < kBoxes - 1 && free; ++b)
                free = b == own || b == 3 || !(glm::all(glm::greaterThanEqual(p, glm::vec3(Data.lo[b]))) && glm::all(glm::lessThanEqual(p, glm::vec3(Data.hi[b]))));
            if (free) return false;
        }
        return true;
    }
};

}  // namespace room
