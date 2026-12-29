#pragma once
// The counting behind engine/gfx/Overdraw.h, as the rest of the backend calls it. All on the worker.
#if SE_HAS_VULKAN
#include "VkGlCore.h"

namespace se::vkgl::overdraw {

// Between a frame's begin and its end with the counting on, and not paused.
bool Counting();

struct Counted {
    bool fullScreen = false;
    // Records the draw with this program and the state as it is (g->st).
    std::function<bool(Program&)> record;
};
// Before a draw of `p`: the same draw, only counted.
void CountDraw(Program& p, const Counted& draw);
// Around the real draw, inside its render scope.
void HardwareBegin();
void HardwareEnd();

void ScopeEnded();                                   // the render scope just closed: its depth is compared with the counted one
void DepthCleared();                                 // inside a scope
void FrameBegin(uint32_t width, uint32_t height);    // the window's size
void FrameEnd();                                     // before the frame's commands are submitted
void Collect(uint32_t frameIndex, uint32_t logged);  // that frame's fence has signalled
void Release();

}  // namespace se::vkgl::overdraw

namespace se::vkgl {
// PauseOverdraw and OverdrawMark, on the worker.
void OverdrawPauseNow(bool paused);
void OverdrawMarkNow(const char* name);
}  // namespace se::vkgl
#endif
