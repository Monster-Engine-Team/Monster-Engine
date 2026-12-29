#pragma once
/**
 * How often each pixel is drawn: every draw of every pass counted at every pixel, on Vulkan. docs/Overdraw.md has what the numbers mean.
 *
 *   SetOverdraw({.on = true});
 *   for (const OverdrawPass& p : OverdrawPasses()) ...   // of the last frame read, a few frames late
 *
 * Each draw is made a second time, before the real one, with a shader that only counts: the picture stays the same, the frame is many
 * times slower. Frame times measured with it on say nothing.
 */
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace se::vkgl {

struct OverdrawOptions {
    bool on = false;
    // Whose counts OverdrawCounts holds: a pass by its label, or every pass with depth that is as large as the window.
    std::string pass = "geometry";
    // The picture's size, where it is drawn into a part of the window (an editor's viewport); 0: the window's.
    uint32_t width = 0, height = 0;
};

// The draws of one pass into one target. Full-screen triangles are apart from the geometry of the same pass.
struct OverdrawPass {
    std::string label;  // the pass, and what tells it from the others of that name
    std::string pass;   // as GpuMarks names it
    uint32_t    width = 0, height = 0, layer = 0;
    bool        depth = false, colour = false, fullScreen = false;
    uint32_t    draws   = 0;
    uint32_t    skipped = 0;  // draws not counted: into several layers at once, occlusion tests, a shader that could not be made to count

    uint64_t covered  = 0;  // pixels with a layer or more
    uint64_t layers   = 0;  // fragments of all triangles, hidden ones too
    uint64_t shaded   = 0;  // those the depth lets through when they come: what has to be shaded
    uint64_t written  = 0;  // those not cut out either
    uint64_t lanes    = 0;  // shaded, with the rest of each 2x2 block the GPU runs along: 4 a block a triangle touches
    uint64_t hardware = 0;  // the GPU's own count of fragment shader runs, of the real draws
    uint64_t wrong    = 0;  // pixels where the counted depth is not the real one: over 0, `shaded` and `written` are off there
    uint32_t mostLayers = 0, mostShaded = 0;                 // at one pixel
    std::array<uint32_t, 8> shadedTimes{};  // pixels shaded 0 (hidden or cut), 1, 2, 3, 4, 5 to 8, 9 to 16, more times
};

bool OverdrawSupported();  // Vulkan, and a GPU with fragment shader interlock
void SetOverdraw(const OverdrawOptions& options);
bool OverdrawOn();
std::vector<OverdrawPass> OverdrawPasses();

// The buffer (a GL name, for a storage block) with the counts of OverdrawOptions::pass: uvec4(width, height, passes in it, 0), then two
// words a pixel, bottom row first: layers | shaded << 16, written | lanes << 16 (each up to 65535; lanes times 3).
unsigned OverdrawCounts();

// The draws in between are not counted, and OverdrawCounts holds all those before.
void PauseOverdraw(bool paused);

// GpuMarks: what was drawn since the last mark is the pass `name`'s (a literal).
void OverdrawMark(const char* name);

}  // namespace se::vkgl
