// The barriers of the GL-on-Vulkan backend: GpuWaits says which command waits for which, here it becomes a barrier. All
// pictures stay in one layout, so a wait is one memory barrier.
#if SE_HAS_VULKAN
#include <cstdlib>

#include "VkGlCore.h"
#include "VkGlOverdraw.h"

namespace se::vkgl {

GpuWaits g_waits;

namespace {

struct Stage {
    VkPipelineStageFlags2 stages;
    VkAccessFlags2        reads, writes;
};
constexpr Stage kStages[kUses] = {
    // Args
    {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, 0},
    // Vertex: the arrays and the indices too
    {VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
     VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT},
    // Fragment
    {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT},
    // Target
    {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT},
    // Compute
    {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT},
    // Copy
    {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT},
};

void Emit(const GpuWaits::Wait& wait) {
    if (!wait) return;
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    for (int use = 0; use < kUses; ++use) {
        const Stage& s = kStages[use];
        if (wait.from >> use & 1u) mb.srcStageMask |= s.stages, mb.srcAccessMask |= s.writes;
        if (wait.to >> use & 1u) mb.dstStageMask |= s.stages, mb.dstAccessMask |= s.reads | s.writes;
    }
    if (g->conditional && (wait.to & 1u << static_cast<int>(Use::Args)))  // (BeginIfAny's number is read as a command's sizes are)
        mb.dstStageMask |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT, mb.dstAccessMask |= VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;
    RecordBarrier(mb);
}

// A new command buffer, and what was recorded without being noted, wait for everything.
void SettleUnnoted() {
    Cmd();
    if (g->pendingBarrier) Barrier();
}

}  // namespace

void RecordBarrier(const VkMemoryBarrier2& mb) {
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers    = &mb;
    ++g_tally.barriers;
    vkCmdPipelineBarrier2(Cmd(), &di);
}

bool WaitsTracked() {
    static const bool on = [] {
        const char* v = std::getenv("SE_VK_HAZARDS");
        return !v || v[0] != '0';
    }();
    return on && !overdraw::Counting();
}

void NextCommand(std::initializer_list<Use> does) {
    SettleUnnoted();
    Emit(g_waits.Next(does));
}

void NextScope() {
    SettleUnnoted();
    Emit(g_waits.OpenScope());
}

void BeforeCopy() {
    if (WaitsTracked()) NextCommand({Use::Copy});
    else g_waits.Forget(), Barrier();
}

void AfterCopy() {
    if (!WaitsTracked()) MarkWritten();
}

namespace {
void OpenIfAny() {
    if (!g->conditional || !g->ifAny.buffer || g->ifAnyOpen) return;
    Buffer* b = Buf(g->ifAny.buffer);
    if (!b || !b->own) return;
    EndScope();  // (begun outside a scope, it holds whole ones)
    UseBuffer(*b);
    if (WaitsTracked()) g_waits.Read(b->track, Use::Args), NextCommand({Use::Args});
    else Barrier();
    VkConditionalRenderingBeginInfoEXT bi{VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
    bi.buffer = b->cur.buf;
    bi.offset = b->cur.offset + g->ifAny.at;
    g->CmdBeginConditionalRenderingEXT(Cmd(), &bi);
    g->ifAnyOpen = true;
}
}  // namespace

void CloseIfAny() {
    if (!g->ifAnyOpen) return;
    EndScope();
    g->CmdEndConditionalRenderingEXT(g->cmd);
    g->ifAnyOpen = false;
}

void SetIfAny(IfAny asked) {
    CloseIfAny();
    g->ifAny = asked;
    OpenIfAny();
}

void PauseIfAny(bool paused) { paused ? CloseIfAny() : OpenIfAny(); }

}  // namespace se::vkgl
#endif
