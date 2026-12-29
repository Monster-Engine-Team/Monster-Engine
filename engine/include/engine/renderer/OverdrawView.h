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

#include "engine/gfx/Overdraw.h"

namespace se {

class Shader;
class Renderer;

class OverdrawView {
public:
    enum class Show { Shaded, Layers, Written, Lanes };
    static constexpr int kShows = 4;
    static const char*   Name(Show show);

    static OverdrawView& Get();

    void Start(Renderer& renderer);  // reads the switches, registers the commands
    void Stop();                     // prints the numbers, writes the file

    void               Set(bool on, const std::string& pass = "geometry");
    bool               On() const { return options_.on; }
    const std::string& Pass() const { return options_.pass; }
    Show               Shown() const { return show_; }
    void               SetShown(Show show) { show_ = show; }

    void Draw(int width, int height);  // over the finished picture, before the interface
    void Panel();                      // Dear ImGui: the switches and a table of the passes, in the window that is open

private:
    void RegisterCommands();

    vkgl::OverdrawOptions   options_;
    Show                    show_     = Show::Shaded;
    Renderer*               renderer_ = nullptr;
    std::shared_ptr<Shader> shader_;
    unsigned                vao_ = 0;
    std::string             file_;
};

}  // namespace se
