// How often each pixel is drawn (engine/gfx/Overdraw.h). Each draw is recorded twice: first with its fragment shader wrapped in one that
// counts, without depth test or output, then as it is. The counting shader runs for every fragment, holds its pixel (fragment shader
// interlock, in the order of the triangles) and does the depth test itself against a copy of the depth, so that it knows which fragments
// the real test lets through. When the render scope closes the copy is compared with the real depth: a pixel that differs was counted wrong.
#include "engine/gfx/Overdraw.h"

#if SE_HAS_VULKAN
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

#include "OverdrawShaders.h"
#include "VkGlOverdraw.h"
#include "engine/Log.h"
#include "engine/perf/FrameLog.h"

namespace se::vkgl {
namespace overdraw {
namespace {

constexpr uint32_t    kMostPasses  = 512;                       // a frame
constexpr uint32_t    kMostQueries = 16384;                     // real draws a frame
constexpr const char* kAfterMarks  = "after the last mark";
constexpr GLuint      kFirstName   = kInternalNames + (1u << 24);  // the buffers' names: far from those glGenBuffers gives
constexpr GLuint      kParamsName = kFirstName, kCountsName = kFirstName + 1, kDepthName = kFirstName + 2, kTrueName = kFirstName + 3,
                 kResultsName = kFirstName + 4, kViewName = kFirstName + 5;
constexpr uint32_t kFloatDepth = 1, kDepth24 = 2;

struct Pass {
    const char* name = nullptr;  // until its mark comes
    uint32_t    width = 0, height = 0, layer = 0;
    bool        depth = false, colour = false, fullScreen = false, viewed = false;
    uint32_t    draws = 0, skipped = 0;
};

struct InFlight {
    std::vector<Pass>     passes;
    std::vector<uint32_t> queries;  // each one's pass
    VkBuffer              read      = VK_NULL_HANDLE;
    VmaAllocation         readAlloc = nullptr;
    const uint8_t*        words     = nullptr;
};

struct Target {
    GLuint   colour = 0, depth = 0;
    int      layer = 0, level = 0;
    uint32_t width = 0, height = 0;
    bool     fullScreen = false;
    bool     operator==(const Target&) const = default;
};

std::mutex                g_lock;  // between the caller's thread and the worker: the two below
OverdrawOptions           g_asked;
std::vector<OverdrawPass> g_found;
std::atomic<bool>         g_on{false};

// The worker's.
OverdrawOptions          g_options;
InFlight                 g_frames[kFrames];
std::vector<std::string> g_labelsBefore;  // the passes' of the frame before: which one is looked at is known only from there
VkQueryPool              g_queries = VK_NULL_HANDLE;
std::unique_ptr<Program> g_compare, g_addUp;
uint32_t                 g_windowWidth = 0, g_windowHeight = 0;
uint32_t                 g_named    = 0;      // passes of this frame that have their name
bool                     g_counting = false, g_paused = false, g_open = false, g_queryOpen = false;
bool                     g_depthKept = false;  // the copy holds what the draws so far left
uint32_t                 g_scope     = 0;      // the render scope the copy is of
Target                   g_target;

InFlight& Now() { return g_frames[g->frameIndex]; }

Buffer& Storage(GLuint name, VkDeviceSize bytes) {
    std::unique_ptr<Buffer>& b = g->buffers[name];
    if (!b) b = std::make_unique<Buffer>();
    if (b->size < bytes) {
        EndScope();
        BufferData(*b, static_cast<GLsizeiptr>(bytes), nullptr, GL_STATIC_DRAW);
        Barrier();
        vkCmdFillBuffer(Cmd(), b->own, 0, VK_WHOLE_SIZE, 0);
        MarkWritten();
    }
    return *b;
}

void SetParams(const std::array<uint32_t, 4>& words) {
    std::unique_ptr<Buffer>& b = g->buffers[kParamsName];
    if (!b) b = std::make_unique<Buffer>();
    BufferData(*b, sizeof words, words.data(), GL_STREAM_DRAW);
}

void BindStorage() {
    g->st.ubo[kDrawBlock] = {kParamsName, 0, 0};
    const std::pair<int, GLuint> at[] = {{kCounts, kCountsName}, {kDepth, kDepthName}, {kTrueDepth, kTrueName}, {kResults, kResultsName}, {kView, kViewName}};
    for (const auto& [slot, name] : at) g->st.ssbo[slot] = {name, 0, 0};
}

std::unique_ptr<Program> MakeCompute(const char* source) {
    auto p = std::make_unique<Program>();
    LinkSources(*p, {GL_COMPUTE_SHADER}, {source});
    if (!p->linked) SE_LOG_ERROR("[overdraw] {}", p->log);
    return p;
}

void RunOver(Program& p, uint32_t width, uint32_t height, const std::array<uint32_t, 4>& params) {
    if (!p.linked) return;
    const State kept = g->st;
    BindStorage();
    SetParams(params);
    DispatchProgram(p, (width + 7) / 8, (height + 7) / 8, 1);
    g->st = kept;
}

// The label a pass had in the frame before, if the frames are alike.
bool LookedAt(const Target& t, uint32_t index) {
    if (g_options.pass == "geometry") return t.depth && !t.fullScreen && t.width == g_windowWidth && t.height == g_windowHeight;
    return index < g_labelsBefore.size() && g_labelsBefore[index] == g_options.pass;
}

void ClosePass() {
    EndScope();
    if (!g_open) return;
    g_open              = false;
    const uint32_t at   = static_cast<uint32_t>(Now().passes.size() - 1);
    const Pass&    pass = Now().passes.back();
    if (pass.viewed) Storage(kViewName, 16 + static_cast<VkDeviceSize>(pass.width) * pass.height * 8);
    RunOver(*g_addUp, pass.width, pass.height, {pass.width, pass.height, at, pass.viewed ? 1u : 0u});
}

bool OpenPass(const Target& t) {
    if (Now().passes.size() >= kMostPasses) {
        LogOnce("more than 512 passes in a frame: the rest is not counted for overdraw");
        return false;
    }
    const uint32_t index = static_cast<uint32_t>(Now().passes.size());
    Now().passes.push_back({.width = t.width, .height = t.height, .layer = static_cast<uint32_t>(t.layer), .depth = t.depth != 0, .colour = t.colour != 0,
                            .fullScreen = t.fullScreen, .viewed = LookedAt(t, index)});
    const VkDeviceSize pixels = static_cast<VkDeviceSize>(t.width) * t.height;
    Storage(kCountsName, pixels * 8), Storage(kDepthName, pixels * 4), Storage(kTrueName, pixels * 4);
    Storage(kResultsName, VkDeviceSize{kMostPasses} * kResultWords * 4), Storage(kViewName, 16);
    g_target = t;
    return g_open = true;
}

uint32_t DepthKind(const Texture* t) {
    if (!t) return 0;
    switch (t->fmt.vk) {
        case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return kFloatDepth;
        case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_X8_D24_UNORM_PACK32: return kDepth24;
        default: LogOnce("overdraw: a depth format that is not counted against"); return 0;
    }
}

// The target's depth into the copy; `compare`: how many pixels differ goes to the pass open.
void TakeDepth(bool compare) {
    Texture* t = Tex(g_target.depth);
    const uint32_t kind = DepthKind(t);
    if (!kind) return;
    EndScope();
    Buffer& to = Storage(kTrueName, static_cast<VkDeviceSize>(g_target.width) * g_target.height * 4);
    Barrier();
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, static_cast<uint32_t>(g_target.level), static_cast<uint32_t>(g_target.layer), 1};
    region.imageExtent      = {g_target.width, g_target.height, 1};
    vkCmdCopyImageToBuffer(Cmd(), t->image, VK_IMAGE_LAYOUT_GENERAL, to.own, 1, &region);
    MarkWritten();
    const GLint mask = kind == kDepth24 ? 0xffffff : -1;
    SetUniform(*g_compare, UniformLocation(*g_compare, "uMask"), 1, 1, nullptr, &mask, false);
    RunOver(*g_compare, g_target.width, g_target.height,
            {g_target.width, g_target.height, static_cast<uint32_t>(Now().passes.size() - 1), compare ? 1u : 0u});
}

GLuint FirstColour(const Framebuffer& fb) {
    for (int i = 0; i < fb.numDrawBuffers && i < kMaxDrawBuffers; ++i) {
        if (!g->scope.colorPresent[i]) continue;
        return g->st.drawFb == 0 ? fb.color[0].tex : fb.color[fb.drawBuffers[i] - GL_COLOR_ATTACHMENT0].tex;
    }
    return 0;
}

Target TargetNow(bool fullScreen) {
    const Framebuffer& fb = *Fb(g->st.drawFb);
    const Attachment&  at = fb.depth.tex ? fb.depth : fb.color[0];
    return {.colour = FirstColour(fb), .depth = fb.depth.tex, .layer = at.layer, .level = at.level,
            .width = g->scope.width, .height = g->scope.height, .fullScreen = fullScreen};
}

// `p` with its fragment shader counting, made when first asked for. Null: it cannot. (One that stores things is not run a second time: the
// fragments it cuts out are counted as written.)
Program* CountingTwin(Program& p) {
    if (p.counting) return p.counting->linked ? p.counting.get() : nullptr;
    p.counting = std::make_unique<Program>();
    const std::string& source = p.fragmentSource;
    const size_t       line   = source.find("#version");
    if (line == std::string::npos) return nullptr;
    const size_t body    = source.find('\n', line) + 1;
    std::string  counted = source.substr(0, line) + kCountHead + source.substr(body);
    if (p.writesDepth) counted += "\n#define SE_OD_WRITES_DEPTH\n#define SE_OD_RUNS\n";
    else if (p.cutsOut && !p.stores) counted += "\n#define SE_OD_RUNS\n";
    counted += kCountTail;
    LinkSources(*p.counting, {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}, {p.vertexSource, counted});
    if (p.counting->linked) return p.counting.get();
    const std::string& log = p.counting->log;
    SE_LOG_WARN("[overdraw] the draws of {} are not counted: {}", p.label.empty() ? "a program" : p.label, log.substr(0, log.find('\n', log.find("ERROR"))));
    return nullptr;
}

// The uniforms and units set for `p`. (The counting shader has more bindings, and may have fewer: what only an output needs is gone.)
void CopyInputs(const Program& p, Program& twin) {
    std::memcpy(twin.uniforms.data(), p.uniforms.data(), std::min(twin.uniforms.size(), p.uniforms.size()));
    twin.uniformsDirty = true;
    for (Resource& to : twin.resources)
        for (const Resource& from : p.resources)
            if (from.kind == to.kind && from.name == to.name && from.slot.size() == to.slot.size()) to.slot = from.slot;
}

uint32_t FunctionIndex(GLenum f) { return f - GL_NEVER; }  // GL_NEVER to GL_ALWAYS: 0 to 7, as the shader has them

// The pass and the depth copy the draw needs, with the scope open. False: not to be counted.
bool Ready(const Counted& draw) {
    if (!EnsureScope()) return false;
    if (const Target t = TargetNow(draw.fullScreen); !g_open || !(t == g_target)) {
        ClosePass();
        if (!OpenPass(t)) return false;
        g_depthKept = false;
        if (!EnsureScope()) return false;
    }
    if (g->scope.layers > 1 || g->st.activeOcclusion) {
        ++Now().passes.back().skipped;
        g_depthKept = false;
        return false;
    }
    if (g_target.depth && (!g_depthKept || g_scope != g->scope.serial)) {
        g_depthKept = false;
        TakeDepth(false);
        if (!EnsureScope()) return false;
        g_depthKept = true;
    }
    g_scope = g->scope.serial;
    return true;
}

}  // namespace

bool Counting() { return g_counting && !g_paused; }

void CountDraw(Program& p, const Counted& draw) {
    if (!Ready(draw)) return;
    Pass&    pass = Now().passes.back();
    Program* twin = CountingTwin(p);
    if (!twin) {
        ++pass.skipped;
        g_depthKept = false;
        return;
    }
    ++pass.draws;
    CopyInputs(p, *twin);
    const State    kept = g->st;
    const uint32_t kind = g->st.depthTest && g->scope.hasDepth ? DepthKind(Tex(g_target.depth)) : 0;
    BindStorage();
    SetParams({g_target.width, kind, FunctionIndex(g->st.depthFunc), g->st.depthWrite ? 1u : 0u});
    g->st.depthTest = g->st.depthWrite = g->st.blend = false;
    std::fill(std::begin(g->st.colorMask), std::end(g->st.colorMask), false);
    draw.record(*twin);
    g->st = kept;
    // (Loose ends of the scope: the draw wrote buffers the next pass reads.)
    MarkWritten();
}

void HardwareBegin() {
    if (!g_open || !g->scope.active || Now().queries.size() >= kMostQueries) return;
    if (!g_queries) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType          = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        qi.queryCount         = kMostQueries * kFrames;
        qi.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (!g->passStatistics || vkCreateQueryPool(g->dev, &qi, nullptr, &g_queries) != VK_SUCCESS) return;
        vkResetQueryPool(g->dev, g_queries, 0, qi.queryCount);
    }
    vkCmdBeginQuery(Cmd(), g_queries, g->frameIndex * kMostQueries + static_cast<uint32_t>(Now().queries.size()), 0);
    Now().queries.push_back(static_cast<uint32_t>(Now().passes.size() - 1));
    g_queryOpen = true;
}

void HardwareEnd() {
    if (!g_queryOpen) return;
    vkCmdEndQuery(Cmd(), g_queries, g->frameIndex * kMostQueries + static_cast<uint32_t>(Now().queries.size() - 1));
    g_queryOpen = false;
}

void ScopeEnded() {
    if (!g_open || !g_depthKept || !g_target.depth) return;
    g_depthKept = false;  // (first: TakeDepth closes scopes too)
    TakeDepth(true);
}

void DepthCleared() { g_depthKept = false; }

// --- a frame -------------------------------------------------------------------------------------

namespace {

std::string LabelOf(const std::vector<Pass>& passes, size_t at) {
    const Pass& p     = passes[at];
    const auto  alike = [&](const Pass& o) { return o.fullScreen == p.fullScreen && std::strcmp(o.name, p.name) == 0; };
    std::string label = std::string(p.name) + (p.fullScreen ? " (full screen)" : "");
    const auto  before = std::count_if(passes.begin(), passes.begin() + static_cast<std::ptrdiff_t>(at), alike);
    return before ? label + " #" + std::to_string(before + 1) : label;
}

void NameSince(const char* name) {
    std::vector<Pass>& passes = Now().passes;
    bool               wrong  = false;
    for (; g_named < passes.size(); ++g_named) {
        passes[g_named].name = name;
        wrong |= passes[g_named].viewed && g_options.pass != "geometry" && LabelOf(passes, g_named) != g_options.pass;
    }
    if (!wrong) return;
    EndScope();  // the frame is not like the one before: another pass's counts, taken out again
    Barrier();
    vkCmdFillBuffer(Cmd(), Buf(kViewName)->own, 0, VK_WHOLE_SIZE, 0);
    MarkWritten();
}

void Mark(const char* name) {
    if (!g_counting) return;
    ClosePass();
    NameSince(name);
}

void SetPaused(bool paused) {
    if (g_counting && paused) ClosePass();
    g_paused = paused;
}

OverdrawPass Read(const InFlight& frame, size_t at) {
    const Pass&  p = frame.passes[at];
    OverdrawPass out{.label = LabelOf(frame.passes, at), .pass = p.name, .width = p.width, .height = p.height, .layer = p.layer, .depth = p.depth,
                     .colour = p.colour, .fullScreen = p.fullScreen, .draws = p.draws, .skipped = p.skipped};
    uint32_t w[kResultWords];
    std::memcpy(w, frame.words + at * sizeof w, sizeof w);
    const auto wide = [&](int i) { return w[i] | static_cast<uint64_t>(w[i + 1]) << 32; };
    out.layers = wide(0), out.shaded = wide(2), out.written = wide(4), out.lanes = wide(6) / 3;
    out.covered = w[8], out.wrong = w[10], out.mostLayers = w[11], out.mostShaded = w[12];
    std::copy_n(w + 13, out.shadedTimes.size(), out.shadedTimes.begin());
    return out;
}

void LogPass(uint32_t frame, const OverdrawPass& p) {
    const std::string owner = p.pass + (p.fullScreen ? " (full screen)" : "");
    const std::pair<const char*, uint64_t> counts[] = {{"overdraw: pixels covered", p.covered}, {"overdraw: layers", p.layers},
                                                       {"overdraw: shaded", p.shaded}, {"overdraw: written", p.written},
                                                       {"overdraw: lanes", p.lanes}, {"overdraw: runs by the GPU's count", p.hardware},
                                                       {"overdraw: depth wrong", p.wrong}, {"overdraw: draws not counted", p.skipped}};
    for (const auto& [name, value] : counts)
        if (value) perf::FrameLog::Get().CountOf(frame, owner, name, static_cast<double>(value));
}

bool MakeReadBack(InFlight& f) {
    if (f.read) return true;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = VkDeviceSize{kMostPasses} * kResultWords * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage         = VMA_MEMORY_USAGE_AUTO;
    ac.flags         = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    ac.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(g->vma, &bi, &ac, &f.read, &f.readAlloc, &info) != VK_SUCCESS) return false;
    f.words = static_cast<const uint8_t*>(info.pMappedData);
    return true;
}

void DropBuffers() {
    for (GLuint name = kParamsName; name <= kViewName; ++name) DestroyBuffer(name);
}

}  // namespace

void FrameBegin(uint32_t width, uint32_t height) {
    const bool was = g_counting;
    {
        std::lock_guard hold(g_lock);
        g_options = g_asked;
    }
    g_counting = g_options.on && g->interlock && MakeReadBack(Now());
    if (was && !g_counting) DropBuffers();
    if (!g_counting) return;
    if (!g_compare) g_compare = MakeCompute(kCompare), g_addUp = MakeCompute(kAddUp);
    g_windowWidth = g_options.width ? g_options.width : width, g_windowHeight = g_options.height ? g_options.height : height;
    g_named = 0, g_open = g_depthKept = g_paused = false;
    Barrier();
    for (GLuint name : {kResultsName, kViewName})
        if (Buffer* b = Buf(name); b && b->own) vkCmdFillBuffer(Cmd(), b->own, 0, VK_WHOLE_SIZE, 0);
    MarkWritten();
}

void FrameEnd() {
    if (!g_counting) return;
    Mark(kAfterMarks);
    Buffer* results = Buf(kResultsName);
    if (!results || Now().passes.empty()) return;
    Barrier();
    const VkBufferCopy all{0, 0, Now().passes.size() * kResultWords * 4};
    vkCmdCopyBuffer(Cmd(), results->own, Now().read, 1, &all);
    MarkWritten();
}

void Collect(uint32_t frameIndex, uint32_t logged) {
    InFlight& f = g_frames[frameIndex];
    if (f.passes.empty()) return;
    std::vector<OverdrawPass> found;
    for (size_t i = 0; i < f.passes.size(); ++i) found.push_back(Read(f, i));
    const uint32_t first = frameIndex * kMostQueries;
    for (size_t i = 0; i < f.queries.size(); ++i) {
        uint64_t runs = 0;
        if (vkGetQueryPoolResults(g->dev, g_queries, first + static_cast<uint32_t>(i), 1, 8, &runs, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            found[f.queries[i]].hardware += runs;
    }
    if (!f.queries.empty()) vkResetQueryPool(g->dev, g_queries, first, static_cast<uint32_t>(f.queries.size()));
    f.passes.clear(), f.queries.clear();
    g_labelsBefore.clear();
    for (const OverdrawPass& p : found) {
        g_labelsBefore.push_back(p.label);
        if (perf::FrameLog::On()) LogPass(logged, p);
    }
    std::lock_guard hold(g_lock);
    if (g_on) g_found = std::move(found);  // (else: a frame from before it was turned off)
}

void Release() {
    for (InFlight& f : g_frames) {
        if (f.read) vmaDestroyBuffer(g->vma, f.read, f.readAlloc);
        f = {};
    }
    if (g_queries) vkDestroyQueryPool(g->dev, g_queries, nullptr);
    g_queries = VK_NULL_HANDLE;
    for (std::unique_ptr<Program>* p : {&g_compare, &g_addUp}) {
        if (*p) DestroyProgram(**p);
        p->reset();
    }
    g_counting = false;
}

}  // namespace overdraw

// --- the caller's side ---------------------------------------------------------------------------

bool OverdrawSupported() { return g && g->interlock; }

void SetOverdraw(const OverdrawOptions& options) {
    std::lock_guard hold(overdraw::g_lock);
    overdraw::g_asked = options;
    overdraw::g_on    = options.on;
    if (!options.on) overdraw::g_found.clear();
}

bool OverdrawOn() { return overdraw::g_on; }

std::vector<OverdrawPass> OverdrawPasses() {
    std::lock_guard hold(overdraw::g_lock);
    return overdraw::g_found;
}

unsigned OverdrawCounts() { return overdraw::kViewName; }

void OverdrawPauseNow(bool paused) { overdraw::SetPaused(paused); }
void OverdrawMarkNow(const char* name) { overdraw::Mark(name); }

}  // namespace se::vkgl

#else

namespace se::vkgl {
bool                      OverdrawSupported() { return false; }
void                      SetOverdraw(const OverdrawOptions&) {}
bool                      OverdrawOn() { return false; }
std::vector<OverdrawPass> OverdrawPasses() { return {}; }
unsigned                  OverdrawCounts() { return 0; }
void                      PauseOverdraw(bool) {}
void                      OverdrawMark(const char*) {}
}  // namespace se::vkgl
#endif
