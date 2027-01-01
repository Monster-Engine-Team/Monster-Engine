#pragma once
/**
 * TestRun.h - what the arguments of a built game ask for: a run without a person, for tests. It
 * plays some frames with keys pressed for it, writes pictures and ends (docs/Editor.md).
 */
#include <filesystem>
#include <string>
#include <vector>

#include "engine/input/GamepadCodes.h"
#include "engine/input/KeyCodes.h"
#include "engine/input/MouseCodes.h"

namespace mst {

class TestRun {
   public:
    // False if the arguments are wrong. A game that is started without any of ours is played as
    // usual, whatever else it was given.
    bool Read(const std::vector<std::string>& args, std::string* error);

    // Before and after the update and drawing of each frame. End is true after the last one.
    void Begin();
    bool End();

    bool Wanted() const {
        return wanted_;
    }
    // In the background: no window, no waiting, each frame 1/60 s.
    bool Hidden() const {
        return frames_ > 0 && !window_;
    }
    bool RealTime() const {
        return frames_ == 0 || realTime_;
    }

    bool cookTextures = false;
    std::string           scene;  // empty: the project's first
    int                   width = 1280, height = 720;
    std::filesystem::path save;  // empty: a folder for tests

   private:
    struct Press {
        enum class Kind { Key, Mouse, Click, Pad, Axis } kind = Kind::Key;
        int   code = 0, from = 1, to = 1;
        float x = 0, y = 0;  // Click: where. Axis: how far
    };
    struct Picture {
        int                   frame = 0;  // 0: the last
        std::filesystem::path file;
    };

    bool ReadPress(const std::string& option, const std::string& text);
    void Take(const std::filesystem::path& file);
    void Report() const;

    std::vector<Press>   presses_;
    std::vector<Picture> pictures_;
    bool                 wanted_ = false, realTime_ = false, window_ = false, failed_ = false;
    int                  stageFrame_ = 0;
    std::string          stageDir_;
    int                  frames_ = 0, frame_ = 0;
    double               from_ = 0, first_ = 0, last_ = 0, slowest_ = 0;
};

}  // namespace mst
