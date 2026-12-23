#pragma once
// The two rooms, live, to walk through. Or a few set views saved to pictures beside the same by traced paths (--shot).
#include <memory>
#include <string>

#include "RoomLight.h"
#include "engine/ImGuiLayer.h"
#include "engine/Layer.h"

namespace room {

struct Options {
    int         Texels = 128, Every = 4, View = -1, Part = 0, Paths = 1024, Width = 1600, Height = 900;
    float       Door = -1.0f, First = 1.5958f, Close = 0.5f, Stops = 0.0f;  // Door below 0: it opens and closes by itself
    Eye         At{};            // where the picture is taken from, if AtEye
    bool        AtEye = false;
    float       Glow = 0.0f, Torch = 0.0f, Lamp = 1.0f;
    std::string Ghost;           // with Shot: what moves (lamp, box, torch, door, off), then a picture on the way and one after it stood still
    bool        World = true;    // probes in the world, or a probe a texel on every surface
    int         Frames = 45;     // what moves, for so many of 60 a second
    std::string Truth;           // where the paths are kept between runs, the first part of their names
    std::string Set;             // name=value,... of the probes in the world: cell, smallest, first, apart, second, kept, life
    std::string Shot;  // where the pictures go, the first part of their names
};
extern Options gOptions;

class RoomLayer : public se::Layer {
   public:
    RoomLayer() : Layer("Two rooms") {}
    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    void OnImGuiRender() override {
        if (!ownImGui_ && gOptions.Shot.empty()) Panel();
    }

   private:
    void Walk(float dt);
    void Panel();
    void Shoot();
    void Ghost();
    void Move(float dt);
    void HoldTorch(const Eye& eye);
    void Tell(const char* what, const std::string& map) const;
    float Exposure() const;

    std::unique_ptr<RoomLight>      light_;
    std::unique_ptr<se::ImGuiLayer> ownImGui_;
    Eye   eye_;
    float stops_ = 0.0f, doorTime_ = 0.0f, lampTime_ = 0.0f, zoom_ = 1.0f;
    bool  door_ = true, box_ = true, running_ = true, reference_ = false, again_ = true, lamp_ = false, lit_ = true, torch_ = false;
    int   shot_ = 0, part_ = 0;
};

}  // namespace room
