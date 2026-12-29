#pragma once
/**
 * The debug view of overdraw: the picture coloured by how often each pixel was drawn, and the numbers of each pass
 * (engine/gfx/Overdraw.h counts them; docs/Overdraw.md). Application draws it in any program made with the engine:
 *
 *   SE_OVERDRAW=1            from the start: all passes with depth that are as large as the window
 *   SE_OVERDRAW=gbuffer      one pass, by its label
 *   SE_OVERDRAW_SHOW=lanes   what is coloured: shaded (default), layers, written, lanes
 *   SE_OVERDRAW_FILE=x.json  the last frame's numbers, when the program ends
 *   console: overdraw [off | on | list | <pass>], overdraw.show <what>
 */
#include <memory>
#include <string>

#include <glm.hpp>

#include "engine/gfx/Overdraw.h"

namespace se {

class Shader;
class Renderer;

class OverdrawView {
public:
    enum class Show { Shaded, Layers, Written, Lanes };
    static constexpr int kShows = 4;
    static const char*   Name(Show show);
    // The colours: 0, 1, 2, 3, 4, 5 to 8, 9 to 16 times, more (as OverdrawPass::shadedTimes).
    static constexpr int kSteps = 8;
    static glm::vec3     Colour(int step);
    static const char*   StepName(int step);

    // What the picture coloured now says of the frame before last, over all its passes.
    struct Summary {
        double   perPixel = 0.0;  // of the picture, empty ones too
        uint32_t most     = 0;    // at one pixel, in one pass; 0: not counted (written, lanes)
        uint32_t passes   = 0;
    };
    Summary Sum() const;

    static OverdrawView& Get();

    void Start(Renderer& renderer);  // reads the switches, registers the commands
    void Stop();                     // prints the numbers, writes the file

    void               Set(bool on, const std::string& pass = "geometry");
    bool               On() const { return options_.on; }
    const std::string& Pass() const { return options_.pass; }
    Show               Shown() const { return show_; }
    void               SetShown(Show show) { show_ = show; }

    // The picture is a part of the window of this size: whoever owns it calls DrawHere. 0, 0: the window again.
    void Within(uint32_t width, uint32_t height);

    void Draw(int width, int height);      // over the finished window, before the interface
    void DrawHere(int width, int height);  // into the framebuffer that is bound, without the key
    void Panel();                      // Dear ImGui: the switches and a table of the passes, in the window that is open

private:
    void RegisterCommands();
    void Paint(int width, int height, bool key);

    vkgl::OverdrawOptions   options_;
    Show                    show_     = Show::Shaded;
    Renderer*               renderer_ = nullptr;
    std::shared_ptr<Shader> shader_;
    unsigned                vao_ = 0;
    std::string             file_;
};

}  // namespace se
