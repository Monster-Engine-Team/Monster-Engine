// Draws, dispatches, clears, read-backs and queries for the GL-on-Vulkan backend: GL state turned
// into dynamic state, descriptor sets and render scopes at the moment a command needs them.
#if SE_HAS_VULKAN
#include "engine/renderer/GpuMarks.h"
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>

#include "engine/perf/FrameLog.h"
#include "VkGlCore.h"
#include "VkGlOverdraw.h"
#include "engine/Log.h"

namespace se::vkgl {

// --- diagnostics -----------------------------------------------------------------------------------

namespace {
GLuint             g_traceProg  = 0;  // consecutive draws of one program are printed as one line
int                g_traceDraws = 0;
std::set<GLuint>   g_tracedProgs;     // programs already described in this trace
}  // namespace

void Trace(const char* fmt, ...) {
    if (!g->tracing) return;
    char    buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::printf("## vk %s\n", buf);
}

std::string TexDesc(GLuint name) {
    Texture* t = name ? Tex(name) : nullptr;
    if (!t) return "t" + std::to_string(name) + "(none)";
    char buf[160];
    std::snprintf(buf, sizeof buf, "t%u %ux%u%s%s fmt 0x%X lv %u", name, t->width, t->height,
                  t->layers > 1 ? ("x" + std::to_string(t->layers)).c_str() : "",
                  t->target == GL_TEXTURE_3D ? ("x" + std::to_string(t->depth) + "(3d)").c_str() : "", t->internalFormat, t->levels);
    return buf;
}

void TraceFlush() {
    if (g_traceDraws) Trace("  %d draws prog %u", g_traceDraws, g_traceProg);
    g_traceDraws = 0;
}

namespace {

// First lines of a program's last shader that say what it is (a comment or a name), once per trace.
void TraceProgram(GLuint name, const Program& p) {
    if (!g_tracedProgs.insert(name).second) return;
    std::string what;
    for (GLuint s : p.shaders) {
        auto it = g->shaderObjs.find(s);
        if (it == g->shaderObjs.end()) continue;
        const std::string& src = it->second->source;
        size_t pos = 0;
        what.clear();
        for (int lines = 0; pos < src.size() && lines < 40 && what.size() < 150; ++lines) {
            size_t e = src.find('\n', pos);
            if (e == std::string::npos) e = src.size();
            std::string l = src.substr(pos, e - pos);
            pos = e + 1;
            if (l.rfind("#version", 0) == 0 || l.find_first_not_of(" \t\r") == std::string::npos) continue;
            if (l.rfind("uniform", 0) == 0 || l.rfind("//", 0) == 0 || l.find("main") != std::string::npos) what += l.substr(0, 60) + " | ";
        }
    }
    std::string res;
    for (const Resource& r : p.resources) {
        const char* k = r.kind == ResKind::Sampler ? "tex" : r.kind == ResKind::Image ? "img" : r.kind == ResKind::Ubo ? "ubo" : r.kind == ResKind::Ssbo ? "ssbo" : "uniforms";
        res += std::string(k) + ":" + r.name + "@" + std::to_string(r.binding) + " ";
    }
    Trace("    program %u%s: %s", name, p.compute ? " (compute)" : "", what.c_str());
    Trace("    program %u resources: %s", name, res.c_str());
}

void TraceDraw(GLuint prog, const Program& p) {
    TraceProgram(prog, p);
    if (prog != g_traceProg) {
        TraceFlush();
        g_traceProg = prog;
    }
    ++g_traceDraws;
}

bool g_occlusionOpen = false;  // a Vulkan occlusion query is running in the current scope

VkBlendFactor Factor(GLenum f) {
    switch (f) {
        case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
        case GL_ONE: return VK_BLEND_FACTOR_ONE;
        case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
        case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
        case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
        case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
        case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case GL_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case GL_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case GL_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case GL_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default: return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp BlendOp(GLenum e) {
    switch (e) {
        case GL_FUNC_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
        case GL_FUNC_REVERSE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case GL_MIN: return VK_BLEND_OP_MIN;
        case GL_MAX: return VK_BLEND_OP_MAX;
        default: return VK_BLEND_OP_ADD;
    }
}

VkPrimitiveTopology Topology(GLenum mode) {
    switch (mode) {
        case GL_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case GL_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case GL_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case GL_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case GL_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case GL_LINE_LOOP: LogOnce("GL_LINE_LOOP drawn as a line strip"); return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkFormat AttribFormat(const VertexAttrib& a) {
    const int n = std::clamp(a.size, 1, 4) - 1;
    auto pick = [n](VkFormat f1, VkFormat f2, VkFormat f3, VkFormat f4) {
        const VkFormat f[4] = {f1, f2, f3, f4};
        return f[n];
    };
    switch (a.type) {
        case GL_FLOAT: return pick(VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT);
        case GL_HALF_FLOAT: return pick(VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT);
        case GL_UNSIGNED_BYTE:
            if (a.integer) return pick(VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT);
            if (a.normalized) return pick(VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM);
            return pick(VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED);
        case GL_BYTE:
            if (a.integer) return pick(VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT);
            if (a.normalized) return pick(VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM);
            return pick(VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED);
        case GL_UNSIGNED_SHORT:
            if (a.integer) return pick(VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT);
            if (a.normalized) return pick(VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM);
            return pick(VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED);
        case GL_SHORT:
            if (a.integer) return pick(VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT);
            if (a.normalized) return pick(VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM);
            return pick(VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED);
        case GL_UNSIGNED_INT: return pick(VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT);
        case GL_INT: return pick(VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT);
        case GL_INT_2_10_10_10_REV: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
        default: LogOnce("vertex attribute type " + std::to_string(a.type)); return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

uint32_t AttribBytes(const VertexAttrib& a) {
    switch (a.type) {
        case GL_UNSIGNED_BYTE: case GL_BYTE: return a.size;
        case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2 * a.size;
        case GL_INT_2_10_10_10_REV: return 4;
        default: return 4 * a.size;
    }
}

// Dynamic state lives as long as the command buffer (render scopes, barriers and shader binds keep
// it), so a draw sets only what differs from the last one recorded there.
struct DynamicState {
    uint64_t                submit = 0;  // the command buffer it was set in (submitSerial)
    VkViewport              viewport{};
    VkRect2D                scissor{};
    VkCullModeFlags         cull       = 0;
    VkFrontFace             frontFace  = VK_FRONT_FACE_CLOCKWISE;
    VkBool32                depthTest  = VK_FALSE, depthWrite = VK_FALSE, biasEnable = VK_FALSE;
    VkCompareOp             depthOp    = VK_COMPARE_OP_LESS;
    float                   bias[2]    = {0.0f, 0.0f};
    VkPrimitiveTopology     topology   = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    float                   lineWidth  = 1.0f;
    VkPolygonMode           polygon    = VK_POLYGON_MODE_FILL;
    int                     colorCount = 0;
    VkBool32                blend[kMaxDrawBuffers]{};
    VkColorBlendEquationEXT equation[kMaxDrawBuffers]{};
    VkColorComponentFlags   writeMask[kMaxDrawBuffers]{};
} g_dyn;

template <class T>
bool Differs(T& last, const T& now, bool all) {
    if (!all && std::memcmp(&last, &now, sizeof(T)) == 0) return false;
    last = now;
    return true;
}

void ApplyState(GLenum mode) {
    VkCommandBuffer c   = Cmd();
    const State&    st  = g->st;
    DynamicState&   d   = g_dyn;
    const bool      all = d.submit != g->submitSerial;
    if (all) {  // fixed for the whole backend
        d.submit     = g->submitSerial;
        d.bias[0]    = std::numeric_limits<float>::quiet_NaN();  // never equal: set at the first use
        d.colorCount = 0;
        vkCmdSetRasterizerDiscardEnable(c, VK_FALSE);
        vkCmdSetDepthBoundsTestEnable(c, VK_FALSE);
        vkCmdSetStencilTestEnable(c, VK_FALSE);
        vkCmdSetPrimitiveRestartEnable(c, VK_FALSE);
        g->CmdSetRasterizationSamplesEXT(c, VK_SAMPLE_COUNT_1_BIT);
        const VkSampleMask mask = ~0u;
        g->CmdSetSampleMaskEXT(c, VK_SAMPLE_COUNT_1_BIT, &mask);
        g->CmdSetAlphaToCoverageEnableEXT(c, VK_FALSE);
        g->CmdSetDepthClipNegativeOneToOneEXT(c, VK_TRUE);
    }
    const VkViewport vp{static_cast<float>(st.viewport[0]), static_cast<float>(st.viewport[1]),
                        static_cast<float>(std::max(st.viewport[2], 1)), static_cast<float>(std::max(st.viewport[3], 1)), 0.0f, 1.0f};
    if (Differs(d.viewport, vp, all)) vkCmdSetViewportWithCount(c, 1, &vp);
    VkRect2D sc{{0, 0}, {g->scope.width, g->scope.height}};
    if (st.scissorTest) {
        int x = st.scissor[0], y = st.scissor[1], w = st.scissor[2], h = st.scissor[3];
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        sc = {{x, y}, {static_cast<uint32_t>(std::max(w, 0)), static_cast<uint32_t>(std::max(h, 0))}};
    }
    if (Differs(d.scissor, sc, all)) vkCmdSetScissorWithCount(c, 1, &sc);
    const VkCullModeFlags cull = !st.cull ? VK_CULL_MODE_NONE
                               : st.cullFace == GL_FRONT ? VK_CULL_MODE_FRONT_BIT
                               : st.cullFace == GL_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_BACK_BIT;
    if (Differs(d.cull, cull, all)) vkCmdSetCullMode(c, cull);
    // Same rows in memory as GL, so the sign of a triangle's area flips: GL's CCW is Vulkan's CW.
    const VkFrontFace ff = st.frontFace == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if (Differs(d.frontFace, ff, all)) vkCmdSetFrontFace(c, ff);
    const VkBool32 depth = st.depthTest && g->scope.hasDepth;
    if (Differs(d.depthTest, depth, all)) vkCmdSetDepthTestEnable(c, depth);
    const VkBool32 dw = depth && st.depthWrite;
    if (Differs(d.depthWrite, dw, all)) vkCmdSetDepthWriteEnable(c, dw);
    const VkCompareOp op = CompareOp(st.depthFunc);
    if (Differs(d.depthOp, op, all)) vkCmdSetDepthCompareOp(c, op);
    const VkBool32 biasOn = st.polyOffsetFill;
    if (Differs(d.biasEnable, biasOn, all)) vkCmdSetDepthBiasEnable(c, biasOn);
    if (biasOn && (d.bias[0] != st.polyUnits || d.bias[1] != st.polyFactor)) {
        d.bias[0] = st.polyUnits;
        d.bias[1] = st.polyFactor;
        vkCmdSetDepthBias(c, st.polyUnits, 0.0f, st.polyFactor);
    }
    const VkPrimitiveTopology topo = Topology(mode);
    if (Differs(d.topology, topo, all)) vkCmdSetPrimitiveTopology(c, topo);
    const float lw = std::clamp(st.lineWidth, g->props.limits.lineWidthRange[0], g->props.limits.lineWidthRange[1]);
    if (Differs(d.lineWidth, lw, all)) vkCmdSetLineWidth(c, lw);
    const VkPolygonMode pm = st.polygonMode == GL_LINE ? VK_POLYGON_MODE_LINE
                           : st.polygonMode == GL_POINT ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL;
    if (Differs(d.polygon, pm, all)) g->CmdSetPolygonModeEXT(c, pm);
    const int n = g->scope.colorCount;
    if (n > 0) {
        VkBool32                 en[kMaxDrawBuffers];
        VkColorBlendEquationEXT  eq[kMaxDrawBuffers];
        VkColorComponentFlags    wm[kMaxDrawBuffers];
        VkColorComponentFlags    m = 0;
        if (st.colorMask[0]) m |= VK_COLOR_COMPONENT_R_BIT;
        if (st.colorMask[1]) m |= VK_COLOR_COMPONENT_G_BIT;
        if (st.colorMask[2]) m |= VK_COLOR_COMPONENT_B_BIT;
        if (st.colorMask[3]) m |= VK_COLOR_COMPONENT_A_BIT;
        for (int i = 0; i < n; ++i) {
            en[i] = st.blend && !g->scope.colorIsInt[i];
            eq[i] = {Factor(st.blendSrcRGB), Factor(st.blendDstRGB), BlendOp(st.blendEqRGB),
                     Factor(st.blendSrcA), Factor(st.blendDstA), BlendOp(st.blendEqA)};
            wm[i] = m;
        }
        // Attachments past the last count were never set in this command buffer: all of them again.
        const bool every = all || n > d.colorCount;
        if (n > d.colorCount) d.colorCount = n;
        if (every || std::memcmp(d.blend, en, n * sizeof(VkBool32)) != 0) {
            std::memcpy(d.blend, en, n * sizeof(VkBool32));
            g->CmdSetColorBlendEnableEXT(c, 0, n, en);
        }
        if (every || std::memcmp(d.equation, eq, n * sizeof(VkColorBlendEquationEXT)) != 0) {
            std::memcpy(d.equation, eq, n * sizeof(VkColorBlendEquationEXT));
            g->CmdSetColorBlendEquationEXT(c, 0, n, eq);
        }
        if (every || std::memcmp(d.writeMask, wm, n * sizeof(VkColorComponentFlags)) != 0) {
            std::memcpy(d.writeMask, wm, n * sizeof(VkColorComponentFlags));
            g->CmdSetColorWriteMaskEXT(c, 0, n, wm);
        }
    }
}

// SE_VK_PROFILE: where a draw's time goes, part by part. The "vi ..." parts sit inside "vertex input".
const char* const kDrawSections[] = {"prepare", "scope", "state", "shaders", "vertex input", "descriptors", "draw command",
                                     "vi buffers", "vi set input", "vi bind"};
constexpr int     kDrawSectionCount = 10;
double            g_drawSectionMs[kDrawSectionCount] = {};
uint64_t          g_drawCount = 0;
uint64_t          g_viCount[3] = {};  // rebakes, vkCmdSetVertexInputEXT, vkCmdBindVertexBuffers2
uint64_t          g_rebakeWhy[4] = {};  // program, VAO version, buffer deleted, program linked

struct SectionTimer {
    int                                   i;
    std::chrono::steady_clock::time_point t0;
    explicit SectionTimer(int section) : i(section) {
        if (g->profile) t0 = std::chrono::steady_clock::now();
    }
    ~SectionTimer() {
        if (g->profile) g_drawSectionMs[i] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
};

bool BindVertexInput(Program& p) {
    VertexArray* va = Vao(g->st.vao);
    if (!va) va = Vao(0);
    VertexArray::Baked* hit = nullptr;
    for (VertexArray::Baked& e : va->baked)
        if (e.program == &p) { hit = &e; break; }
    if (!hit) {
        hit = &va->baked[va->bakedNext];
        va->bakedNext = (va->bakedNext + 1) % 4;
    }
    VertexArray::Baked& k = *hit;
    bool rebake = k.program != &p || k.version != va->version || k.bufferEpoch != g->bufferEpoch || k.programEpoch != g->programEpoch;
    for (uint32_t i = 0; i < k.n && !rebake; ++i)
        if (k.buffers[i] && (k.buffers[i]->cur.buf != VK_NULL_HANDLE) != k.hadStorage[i]) rebake = true;  // storage came or went
    if (rebake) {
        ++g_viCount[0];
        if (k.program != &p) ++g_rebakeWhy[0];
        else if (k.version != va->version) ++g_rebakeWhy[1];
        else if (k.bufferEpoch != g->bufferEpoch) ++g_rebakeWhy[2];
        else if (k.programEpoch != g->programEpoch) ++g_rebakeWhy[3];
        uint32_t n = 0;
        for (const VertexInput& in : p.inputs) {
            for (uint32_t j = 0; j < in.locations && n < kMaxAttribs; ++j) {
                const uint32_t loc = in.location + j;
                if (loc >= kMaxAttribs) continue;
                const VertexAttrib& a = va->attribs[loc];
                Buffer*             b = a.enabled && a.buffer ? Buf(a.buffer) : nullptr;
                k.binds[n]          = {VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT};
                k.attrs[n]          = {VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT};
                k.binds[n].binding  = n;
                k.attrs[n].location = loc;
                k.attrs[n].binding  = n;
                k.buffers[n]        = b;
                k.hadStorage[n]     = b && b->cur.buf;
                if (k.hadStorage[n]) {
                    k.binds[n].stride    = a.stride ? a.stride : AttribBytes(a);
                    k.binds[n].inputRate = a.divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
                    k.binds[n].divisor   = a.divisor ? a.divisor : 1;
                    k.attrs[n].format    = AttribFormat(a);
                    k.offsets[n]         = a.offset;
                } else {
                    k.binds[n].stride    = 0;
                    k.binds[n].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                    k.binds[n].divisor   = 1;
                    k.attrs[n].format    = in.format;
                    k.offsets[n]         = in.integer ? 16 : 0;
                }
                ++n;
            }
        }
        k.n            = n;
        k.program      = &p;
        k.version      = va->version;
        k.bufferEpoch  = g->bufferEpoch;
        k.programEpoch = g->programEpoch;
    }
    const uint32_t n = k.n;
    VkBuffer       bufs[kMaxAttribs];
    VkDeviceSize   offs[kMaxAttribs];
    {
        SectionTimer tb(7);
        const bool   tracked = WaitsTracked();
        for (uint32_t i = 0; i < n; ++i) {
            if (k.hadStorage[i]) {
                Buffer& b = *k.buffers[i];
                UseBuffer(b);  // may move it to a new ring slice
                if (b.own && tracked) g_waits.Read(b.track, Use::Vertex);
                bufs[i] = b.cur.buf;
                offs[i] = b.cur.offset + k.offsets[i];
            } else {
                bufs[i] = g->zeroBuf;
                offs[i] = k.offsets[i];
            }
        }
    }
    // Skipped when the same as the last one set in this command buffer.
    struct Last {
        uint64_t                              submit = 0;
        uint32_t                              n      = ~0u;
        VkVertexInputBindingDescription2EXT   binds[kMaxAttribs];
        VkVertexInputAttributeDescription2EXT attrs[kMaxAttribs];
        VkBuffer                              bufs[kMaxAttribs];
        VkDeviceSize                          offs[kMaxAttribs];
    };
    static Last last;
    const bool  fresh = last.submit != g->submitSerial || last.n != n;
    if (fresh || std::memcmp(last.binds, k.binds, n * sizeof(k.binds[0])) != 0 || std::memcmp(last.attrs, k.attrs, n * sizeof(k.attrs[0])) != 0) {
        SectionTimer ts(8);
        ++g_viCount[1];
        g->CmdSetVertexInputEXT(Cmd(), n, k.binds, n, k.attrs);
        std::memcpy(last.binds, k.binds, n * sizeof(k.binds[0]));
        std::memcpy(last.attrs, k.attrs, n * sizeof(k.attrs[0]));
    }
    if (n && (fresh || std::memcmp(last.bufs, bufs, n * sizeof(bufs[0])) != 0 || std::memcmp(last.offs, offs, n * sizeof(offs[0])) != 0)) {
        SectionTimer tv(9);
        ++g_viCount[2];
        vkCmdBindVertexBuffers2(Cmd(), 0, n, bufs, offs, nullptr, nullptr);
        std::memcpy(last.bufs, bufs, n * sizeof(bufs[0]));
        std::memcpy(last.offs, offs, n * sizeof(offs[0]));
    }
    last.submit = g->submitSerial;
    last.n      = n;
    return true;
}

void BindGraphicsShaders(const Program& p) {
    if (g->boundGraphics == &p) return;
    const VkShaderStageFlagBits stages[3] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
    const VkShaderEXT           shaders[3] = {p.vs, p.fs, VK_NULL_HANDLE};
    g->CmdBindShadersEXT(Cmd(), 2, stages, shaders);
    g->boundGraphics = &p;
}

uint32_t AllocQuerySlot(int pool, bool frameEnd = false) {
    FrameRes& f = Frame();
    // Even a frame that overflows must report the whole frame time.
    const uint32_t reserved = pool == 0 && !frameEnd ? 1u : 0u;
    if (f.querySlotsUsed[pool] >= Ctx::kQueriesPerFrame - reserved) {
        ++f.droppedQueries[pool];
        LogOnce("Vulkan query capacity exhausted; see the frame log for lost samples");
        return ~0u;
    }
    return g->frameIndex * Ctx::kQueriesPerFrame + f.querySlotsUsed[pool]++;
}

void OpenOcclusion() {
    auto it = g->queries.find(g->st.activeOcclusion);
    if (it == g->queries.end()) return;
    const uint32_t slot = AllocQuerySlot(1);
    if (slot == ~0u) {
        // Partial results cannot prove occlusion, even if a later scope fits.
        it->second->ready = true;
        it->second->result = 1;
        return;
    }
    vkCmdBeginQuery(Cmd(), g->queryPools[1], slot, 0);
    it->second->slots.push_back(slot);
    it->second->frame  = g->frameSerial;
    it->second->submit = g->submitSerial;
    g_occlusionOpen    = true;
}

}  // namespace

// --- scopes --------------------------------------------------------------------------------------

void OnScopeEnd() {
    if (g_occlusionOpen) {
        auto it = g->queries.find(g->st.activeOcclusion);
        if (it != g->queries.end() && !it->second->slots.empty())
            vkCmdEndQuery(Cmd(), g->queryPools[1], it->second->slots.back());
        g_occlusionOpen = false;
    }
}

void EndScope() {
    if (!g || !g->scope.active) return;
    OnScopeEnd();
    vkCmdEndRendering(Cmd());
    g->scope.active = false;
    g_waits.CloseScope();
    if (!WaitsTracked()) MarkWritten();
    if (overdraw::Counting()) overdraw::ScopeEnded();
}

namespace {

// What a framebuffer draws into, as vkCmdBeginRendering takes it.
struct Targets {
    VkRenderingAttachmentInfo colors[kMaxDrawBuffers];
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    Scope                     scope;
    uint32_t                  width = ~0u, height = ~0u;

    void Color(int i, const Framebuffer& fb);
    void Depth(const Framebuffer& fb);

private:
    bool Attach(const Attachment& a, Texture& t, VkImageAspectFlags aspect, VkRenderingAttachmentInfo& out);
};

// The attachment kept as the draws before left it, and what the draws leave kept.
bool Targets::Attach(const Attachment& a, Texture& t, VkImageAspectFlags aspect, VkRenderingAttachmentInfo& out) {
    const uint32_t level  = static_cast<uint32_t>(a.level);
    const bool     volume = t.target == GL_TEXTURE_3D;
    const uint32_t layer  = a.layered ? 0u : static_cast<uint32_t>(a.layer);
    const uint32_t layers = !a.layered ? 1u : volume ? std::max(t.depth >> level, 1u) : t.layers;
    out                   = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    out.imageView         = View(t, a.layered ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, level, 1, layer, layers, VK_FORMAT_UNDEFINED, aspect);
    if (!out.imageView) return false;
    out.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    out.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
    out.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    width           = std::min(width, std::max(t.width >> level, 1u));
    height          = std::min(height, std::max(t.height >> level, 1u));
    scope.layers    = std::max(scope.layers, layers);
    if (WaitsTracked()) g_waits.DrawInto(t.track, volume ? Part{.level = level, .levels = 1} : Part{level, 1, layer, layers}, t.fmt.depth);
    return true;
}

void Targets::Color(int i, const Framebuffer& fb) {
    colors[i]          = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    scope.colorCount   = i + 1;
    const GLenum buffer = fb.drawBuffers[i];
    const bool   back   = buffer == GL_BACK || buffer == GL_FRONT || buffer == GL_BACK_LEFT || buffer == GL_FRONT_LEFT;
    int          at     = -1;
    if (g->st.drawFb == 0) at = back ? 0 : -1;
    else if (buffer >= GL_COLOR_ATTACHMENT0 && buffer < GL_COLOR_ATTACHMENT0 + kMaxDrawBuffers) at = static_cast<int>(buffer - GL_COLOR_ATTACHMENT0);
    Texture* t = at >= 0 && fb.color[at].tex ? Tex(fb.color[at].tex) : nullptr;
    if (!t || !t->image || !Attach(fb.color[at], *t, 0, colors[i])) return;
    scope.colorPresent[i] = true;
    scope.colorIsInt[i]   = t->fmt.kind != 0;
}

void Targets::Depth(const Framebuffer& fb) {
    Texture* t = fb.depth.tex ? Tex(fb.depth.tex) : nullptr;
    // (A depth-stencil image needs a view of both aspects to render into.)
    if (!t || !t->image || !Attach(fb.depth, *t, t->fmt.stencil ? t->fmt.aspect : 0, depth)) return;
    scope.hasDepth   = true;
    scope.hasStencil = t->fmt.stencil;
    if (scope.hasStencil) stencil = depth;
}

void TraceScope(const Framebuffer& fb, const Targets& to) {
    TraceFlush();
    std::string colors;
    for (int i = 0; i < fb.numDrawBuffers && i < kMaxDrawBuffers; ++i) {
        const GLenum buffer = fb.drawBuffers[i];
        const int    at     = g->st.drawFb == 0 ? 0 : static_cast<int>(buffer) - GL_COLOR_ATTACHMENT0;
        if (buffer == GL_NONE || at < 0 || at >= kMaxDrawBuffers) {
            colors += "[none] ";
            continue;
        }
        const Attachment& a = fb.color[at];
        colors += "[" + TexDesc(a.tex) + " l" + std::to_string(a.level) + (a.layered ? " layered" : " layer " + std::to_string(a.layer)) + "] ";
    }
    Trace("scope fb %u area %ux%u layers %u viewport %d,%d %dx%d colors %s depth %s", g->st.drawFb, to.width, to.height, to.scope.layers, g->st.viewport[0],
          g->st.viewport[1], g->st.viewport[2], g->st.viewport[3], colors.c_str(), fb.depth.tex ? TexDesc(fb.depth.tex).c_str() : "-");
}

bool InScope(const Framebuffer& fb) { return g->scope.active && g->scope.fb == g->st.drawFb && g->scope.generation == fb.generation; }

// A scope of another framebuffer ended: what a draw reads is asked for outside it.
void EndStaleScope() {
    const Framebuffer* fb = Fb(g->st.drawFb);
    if (fb && !InScope(*fb)) EndScope();
}

// Opens a scope with nothing known of its draws: they are taken to read whatever was written.
bool ScopeToClear() {
    EndStaleScope();
    if (!g->scope.active && WaitsTracked())
        for (Use as : {Use::Args, Use::Vertex, Use::Fragment}) g_waits.AfterAllWrites(as);
    return EnsureScope();
}

}  // namespace

bool EnsureScope() {
    Framebuffer* fb = Fb(g->st.drawFb);
    if (!fb) return false;
    if (InScope(*fb)) return true;
    EndScope();
    Targets to;
    for (int i = 0; i < fb->numDrawBuffers && i < kMaxDrawBuffers; ++i) to.Color(i, *fb);
    to.Depth(*fb);
    if (to.width == ~0u) {
        LogOnce("draw into a framebuffer with no attachments skipped");
        return false;
    }
    if (WaitsTracked()) NextScope();
    else Barrier();
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea           = {{0, 0}, {to.width, to.height}};
    ri.layerCount           = to.scope.layers;
    ri.colorAttachmentCount = static_cast<uint32_t>(to.scope.colorCount);
    ri.pColorAttachments    = to.colors;
    ri.pDepthAttachment     = to.scope.hasDepth ? &to.depth : nullptr;
    ri.pStencilAttachment   = to.scope.hasStencil ? &to.stencil : nullptr;
    TallyTarget(to.width, to.height);
    vkCmdBeginRendering(Cmd(), &ri);
    if (g->tracing) TraceScope(*fb, to);
    static uint32_t scopes = 0;
    g->scope            = to.scope;
    g->scope.active     = true;
    g->scope.serial     = ++scopes;
    g->scope.fb         = g->st.drawFb;
    g->scope.generation = fb->generation;
    g->scope.width      = to.width;
    g->scope.height     = to.height;
    g->dynDirty         = true;
    if (!WaitsTracked()) MarkWritten();
    if (g->st.activeOcclusion) OpenOcclusion();
    return true;
}

// --- commands ------------------------------------------------------------------------------------


void PrintDrawSections() {
    if (!g->profile || !g_drawCount) return;
    for (int i = 0; i < kDrawSectionCount; ++i)
        std::printf("## vk draw %-14s %6.2f us a draw (%llu draws)%c", kDrawSections[i], 1000.0 * g_drawSectionMs[i] / static_cast<double>(g_drawCount),
                    static_cast<unsigned long long>(g_drawCount), 10);
    std::printf("## vk vertex input per draw: rebakes %.3f, set input %.3f, bind buffers %.3f%c", g_viCount[0] / static_cast<double>(g_drawCount),
                g_viCount[1] / static_cast<double>(g_drawCount), g_viCount[2] / static_cast<double>(g_drawCount), 10);
    std::printf("## vk rebake why: program %llu, vao changed %llu, buffer deleted %llu, program linked %llu%c", (unsigned long long)g_rebakeWhy[0],
                (unsigned long long)g_rebakeWhy[1], (unsigned long long)g_rebakeWhy[2], (unsigned long long)g_rebakeWhy[3], 10);
    const char* const cause[] = {"data", "sub data after a draw", "new frame"};
    for (int i = 0; i < 3; ++i)
        std::printf("## vk ring copies (%s): %.1f a frame, %.2f MB a frame%c", cause[i], g->statRenames[i] / static_cast<double>(g->frameSerial),
                    g->statRenameBytes[i] / 1048576.0 / static_cast<double>(g->frameSerial), 10);
    std::printf("## vk buffers moved to device memory %llu, back to the ring %llu%c", (unsigned long long)g->statPromoted,
                (unsigned long long)g->statDemoted, 10);
    std::fflush(stdout);
}

namespace {

// One draw as GL asked for it, to be recorded with its own program and, when overdraw is counted, with the counting one before.
struct DrawCall {
    GLenum       mode      = GL_TRIANGLES;
    GLenum       indexType = GL_UNSIGNED_INT;
    Buffer*      indices   = nullptr;  // null: not indexed
    VkDeviceSize indexAt   = 0;
    GLint        first = 0, baseVertex = 0;
    GLsizei      count = 0, instances = 0;
    Buffer*      commands  = nullptr;  // the GPU sizes it
    VkDeviceSize commandAt = 0;
};

// What a draw reads beside what its program names.
void ReadsOf(const DrawCall& d) {
    if (d.indices && d.indices->own) g_waits.Read(d.indices->track, Use::Vertex);
    if (d.commands && d.commands->own) g_waits.Read(d.commands->track, Use::Args);
}

void Issue(const DrawCall& d) {
    VkCommandBuffer c = Cmd();
    if (d.indices) {
        const VkIndexType it = d.indexType == GL_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16
                             : d.indexType == GL_UNSIGNED_BYTE ? VK_INDEX_TYPE_UINT8 : VK_INDEX_TYPE_UINT32;
        vkCmdBindIndexBuffer(c, d.indices->cur.buf, d.indices->cur.offset + d.indexAt, it);
        if (d.commands) vkCmdDrawIndexedIndirect(c, d.commands->cur.buf, d.commands->cur.offset + d.commandAt, 1, 5 * sizeof(uint32_t));
        else vkCmdDrawIndexed(c, static_cast<uint32_t>(d.count), static_cast<uint32_t>(d.instances), 0, d.baseVertex, 0);
        return;
    }
    if (d.commands) vkCmdDrawIndirect(c, d.commands->cur.buf, d.commands->cur.offset + d.commandAt, 1, 4 * sizeof(uint32_t));
    else vkCmdDraw(c, static_cast<uint32_t>(d.count), static_cast<uint32_t>(d.instances), static_cast<uint32_t>(d.first), 0);
}

// The scope the draw goes in, after what the draw reads: one that is open ends when something it reads was written since.
bool OpenScopeFor(const DrawCall& d) {
    if (!WaitsTracked()) return EnsureScope();
    ReadsOf(d);
    if (g_waits.Needed()) EndScope();
    if (!EnsureScope()) return false;
    g_waits.DrawInScope();
    return true;
}

// `measured`: with the GPU's own count of what it runs.
bool Record(Program& p, const DrawCall& d, bool measured = false) {
    { SectionTimer t(0); Prepare(p); }
    if (d.commands) UseBuffer(*d.commands);
    if (d.indices) UseBuffer(*d.indices);
    EndStaleScope();
    { SectionTimer t(4); BindVertexInput(p); }
    {
        SectionTimer t(5);
        if (!BindDescriptors(p, VK_PIPELINE_BIND_POINT_GRAPHICS)) return g_waits.Forget(), false;
    }
    {
        SectionTimer t(1);
        if (!OpenScopeFor(d)) return g_waits.Forget(), false;
    }
    if (g->tracing) TraceDraw(g->st.program, p);
    { SectionTimer t(2); ApplyState(d.mode); }
    { SectionTimer t(3); BindGraphicsShaders(p); }
    SectionTimer t(6);
    if (measured) overdraw::HardwareBegin();
    Issue(d);
    if (measured) overdraw::HardwareEnd();
    return true;
}

void RecordCounted(Program& p, const DrawCall& d) {
    const bool fullScreen = !d.indices && !d.commands && d.count <= 6 && d.instances == 1 && (!g->st.depthTest || !g->st.depthWrite || p.writesDepth);
    overdraw::CountDraw(p, {.fullScreen = fullScreen, .record = [&](Program& counting) { return Record(counting, d); }});
    Record(p, d, true);
}

// The program in use, if it can draw.
Program* DrawingProgram() {
    auto it = g->programs.find(g->st.program);
    if (it == g->programs.end() || !it->second->linked || it->second->compute || g->skipProgram == g->st.program) return nullptr;
    return it->second.get();
}

Buffer* BoundIndices() {
    VertexArray* va = Vao(g->st.vao);
    Buffer*      ib = va && va->elementBuffer ? Buf(va->elementBuffer) : nullptr;
    if (ib && ib->cur.buf) return ib;
    LogOnce("indexed draw without an element buffer skipped");
    return nullptr;
}

void DrawOnce(Program& p, const DrawCall& d) {
    ++g_drawCount;
    if (overdraw::Counting()) RecordCounted(p, d);
    else Record(p, d);
}

void DrawIndirect(GLenum mode, GLenum indexType, bool indexed, Buffer* cmd, GLintptr offset) {
    Program* p = DrawingProgram();
    if (!p) return;
    if (!cmd || !cmd->cur.buf) {
        LogOnce("indirect draw without a GL_DRAW_INDIRECT_BUFFER skipped");
        return;
    }
    DrawCall d{.mode = mode, .indexType = indexType, .commands = cmd, .commandAt = static_cast<VkDeviceSize>(offset)};
    if (indexed && !(d.indices = BoundIndices())) return;
    ++g_tally.indirect;
    DrawOnce(*p, d);
}

}  // namespace

void Draw(GLenum mode, GLint first, GLsizei count, GLenum indexType, const void* indices, GLsizei instances,
          GLint baseVertex, bool indexed) {
    if (count <= 0 || instances <= 0) return;
    Program* p = DrawingProgram();
    if (!p) return;
    TallyDraw(mode, static_cast<uint64_t>(count), static_cast<uint64_t>(instances));
    DrawCall d{.mode = mode, .indexType = indexType, .indexAt = indexed ? reinterpret_cast<uintptr_t>(indices) : 0, .first = first, .baseVertex = baseVertex,
               .count = count, .instances = instances};
    if (indexed && !(d.indices = BoundIndices())) return;
    DrawOnce(*p, d);
}

void DrawArraysIndirect(GLenum mode, Buffer* cmd, GLintptr offset) { DrawIndirect(mode, 0, false, cmd, offset); }
void DrawElementsIndirect(GLenum mode, GLenum indexType, Buffer* cmd, GLintptr offset) { DrawIndirect(mode, indexType, true, cmd, offset); }

static bool BindCompute(Program& p) {
    if (g->boundCompute != &p) {
        const VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT;
        g->CmdBindShadersEXT(Cmd(), 1, &stage, &p.cs);
        g->boundCompute = &p;
    }
    return BindDescriptors(p, VK_PIPELINE_BIND_POINT_COMPUTE);
}

// One of the backend's own, not GL's program in use.
void DispatchProgram(Program& p, GLuint x, GLuint y, GLuint z) {
    Prepare(p);
    EndScope();
    Barrier();
    if (!BindCompute(p)) return;
    vkCmdDispatch(Cmd(), x, y, z);
    g_waits.Forget();
    MarkWritten();
}

void Dispatch(GLuint x, GLuint y, GLuint z, Buffer* cmd, GLintptr offset) {
    auto pit = g->programs.find(g->st.program);
    if (pit == g->programs.end() || !pit->second->linked || !pit->second->compute) return;
    Program& p = *pit->second;
    if (g->skipProgram == g->st.program) return;
    ++g_tally.dispatches;
    Prepare(p);
    if (cmd) UseBuffer(*cmd);
    EndScope();
    if (g->tracing) {
        TraceFlush();
        TraceProgram(g->st.program, p);
        std::string im;
        for (const Resource& r : p.resources)
            if (r.kind == ResKind::Image)
                for (int s : r.slot)
                    if (s >= 0 && s < kMaxImageUnits)
                        im += "[" + r.name + "=" + TexDesc(g->st.images[s].tex) + " l" + std::to_string(g->st.images[s].level) +
                              (g->st.images[s].layered ? " layered" : "") + " fmt 0x" + std::to_string(g->st.images[s].format) + "] ";
        Trace("dispatch prog %u groups %u %u %u images %s", g->st.program, x, y, z, im.c_str());
    }
    if (!BindCompute(p)) return g_waits.Forget();
    const bool tracked = WaitsTracked();
    if (tracked && cmd && cmd->own) g_waits.Read(cmd->track, Use::Args);
    if (tracked) cmd ? NextCommand({Use::Args, Use::Compute}) : NextCommand({Use::Compute});
    else Barrier(true);
    if (cmd) vkCmdDispatchIndirect(Cmd(), cmd->cur.buf, cmd->cur.offset + static_cast<VkDeviceSize>(offset));
    else vkCmdDispatch(Cmd(), x, y, z);
    if (tracked) return;
    if (g->overlap) g->overlapWritten = true;
    else MarkWritten();
}

void Clear(GLbitfield mask) {
    if (!ScopeToClear()) return;
    if (g->tracing) {
        TraceFlush();
        Trace("  clear%s%s scissor %s", mask & GL_COLOR_BUFFER_BIT ? " color" : "", mask & GL_DEPTH_BUFFER_BIT ? " depth" : "",
              g->st.scissorTest ? "on" : "off");
    }
    const State&      st = g->st;
    VkClearAttachment atts[kMaxDrawBuffers + 1];
    uint32_t          n = 0;
    if (mask & GL_COLOR_BUFFER_BIT) {
        const bool any = st.colorMask[0] || st.colorMask[1] || st.colorMask[2] || st.colorMask[3];
        const bool all = st.colorMask[0] && st.colorMask[1] && st.colorMask[2] && st.colorMask[3];
        if (any && !all) LogOnce("glClear with a partial colour mask clears every channel");
        if (any)
            for (int i = 0; i < g->scope.colorCount; ++i) {
                if (!g->scope.colorPresent[i]) continue;
                VkClearAttachment& a = atts[n++];
                a.aspectMask         = VK_IMAGE_ASPECT_COLOR_BIT;
                a.colorAttachment    = static_cast<uint32_t>(i);
                std::memcpy(a.clearValue.color.float32, st.clearColor, 16);
            }
    }
    VkImageAspectFlags ds = 0;
    if ((mask & GL_DEPTH_BUFFER_BIT) && g->scope.hasDepth && st.depthWrite) ds |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((mask & GL_STENCIL_BUFFER_BIT) && g->scope.hasStencil) ds |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (ds) {
        overdraw::DepthCleared();
        VkClearAttachment& a = atts[n++];
        a.aspectMask         = ds;
        a.clearValue.depthStencil = {st.clearDepth, 0};
    }
    if (!n) return;
    VkClearRect rect{{{0, 0}, {g->scope.width, g->scope.height}}, 0, g->scope.layers};
    if (st.scissorTest) {
        int x = std::max(st.scissor[0], 0), y = std::max(st.scissor[1], 0);
        int x1 = std::min(st.scissor[0] + st.scissor[2], static_cast<int>(g->scope.width));
        int y1 = std::min(st.scissor[1] + st.scissor[3], static_cast<int>(g->scope.height));
        if (x1 <= x || y1 <= y) return;
        rect.rect = {{x, y}, {static_cast<uint32_t>(x1 - x), static_cast<uint32_t>(y1 - y)}};
    }
    vkCmdClearAttachments(Cmd(), n, atts, 1, &rect);
}

void ClearBuffer(GLenum buffer, GLint drawbuffer, const GLfloat* value) {
    if (!value || !ScopeToClear()) return;
    VkClearAttachment a{};
    if (buffer == GL_COLOR) {
        if (drawbuffer < 0 || drawbuffer >= g->scope.colorCount || !g->scope.colorPresent[drawbuffer]) return;
        a.aspectMask      = VK_IMAGE_ASPECT_COLOR_BIT;
        a.colorAttachment = static_cast<uint32_t>(drawbuffer);
        std::memcpy(a.clearValue.color.float32, value, 16);
    } else if (buffer == GL_DEPTH) {
        if (!g->scope.hasDepth) return;
        overdraw::DepthCleared();
        a.aspectMask              = VK_IMAGE_ASPECT_DEPTH_BIT;
        a.clearValue.depthStencil = {value[0], 0};
    } else {
        LogOnce("glClearBuffer of buffer " + std::to_string(buffer));
        return;
    }
    VkClearRect rect{{{0, 0}, {g->scope.width, g->scope.height}}, 0, g->scope.layers};
    vkCmdClearAttachments(Cmd(), 1, &a, 1, &rect);
}

void BlitFramebuffer(const GLint (&from)[4], const GLint (&to)[4], bool linear) {
    const auto color = [](const Framebuffer* fb, GLenum buffer, bool window) -> const Attachment* {
        if (!fb) return nullptr;
        if (window) return &fb->color[0];
        if (buffer < GL_COLOR_ATTACHMENT0 || buffer >= GL_COLOR_ATTACHMENT0 + kMaxDrawBuffers) return nullptr;
        return &fb->color[buffer - GL_COLOR_ATTACHMENT0];
    };
    const Framebuffer *read = Fb(g->st.readFb), *draw = Fb(g->st.drawFb);
    const Attachment*  a = color(read, read ? read->readBuffer : GL_NONE, g->st.readFb == 0);
    const Attachment*  b = color(draw, draw ? draw->drawBuffers[0] : GL_NONE, g->st.drawFb == 0);
    if (a && b && a->tex && b->tex) BlitImage(*a, from, *b, to, linear);
}

void ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* dst) {
    Framebuffer* fb = Fb(g->st.readFb);
    if (!fb) return;
    const Attachment* a = nullptr;
    if (format == GL_DEPTH_COMPONENT || format == GL_DEPTH_STENCIL) a = &fb->depth;
    else if (g->st.readFb == 0) {
        static Attachment front;
        front = {g->frontColor, 0, 0, false};
        const bool f = fb->readBuffer == GL_FRONT || fb->readBuffer == GL_FRONT_LEFT;
        if (f && g->traceOnRead) {
            g->traceOnRead = false;
            g->traceFrame  = g->frameSerial + 1;
        }
        a = f ? &front : &fb->color[0];
    }
    else if (fb->readBuffer >= GL_COLOR_ATTACHMENT0 && fb->readBuffer < GL_COLOR_ATTACHMENT0 + kMaxDrawBuffers)
        a = &fb->color[fb->readBuffer - GL_COLOR_ATTACHMENT0];
    Texture* t = a && a->tex ? Tex(a->tex) : nullptr;
    if (!t) return;
    ReadImage(*t, a->level, a->layer, x, y, w, h, format, type, dst, g->st.packAlignment);
}

// --- queries -------------------------------------------------------------------------------------

void QueryTimestamp(Query& q) {
    q.slots.clear();
    q.ready  = false;
    q.target = GL_TIMESTAMP;
    const uint32_t slot = AllocQuerySlot(0);
    if (slot == ~0u) {
        q.ready  = true;
        q.result = 0;
        return;
    }
    vkCmdWriteTimestamp2(Cmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g->queryPools[0], slot);
    q.slots.push_back(slot);
    q.frame  = g->frameSerial;
    q.submit = g->submitSerial;
}

void QueryBegin(Query& q) {
    q.slots.clear();
    q.ready  = false;
    q.frame  = g->frameSerial;
    q.submit = g->submitSerial;
    if (g->scope.active) OpenOcclusion();  // else at the next scope begin
}

void QueryEnd(Query& q) {
    if (g_occlusionOpen) OnScopeEnd();
    q.submit = g->submitSerial;
    if (!q.ready && q.slots.empty()) {  // nothing drawn while it ran
        q.ready  = true;
        q.result = 0;
    }
}

bool QueryResult(Query& q, bool wait) {
    if (q.ready) return true;
    if (q.submit >= g->submitSerial) {
        if (!wait) return false;
        Flush(true);
    }
    const bool timestamp = q.target == GL_TIMESTAMP;
    uint64_t   acc       = 0;
    for (uint32_t slot : q.slots) {
        uint64_t v[2] = {0, 0};
        const VkQueryResultFlags fl = VK_QUERY_RESULT_64_BIT | (wait ? VK_QUERY_RESULT_WAIT_BIT : VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        const VkResult r = vkGetQueryPoolResults(g->dev, g->queryPools[timestamp ? 0 : 1], slot, 1, sizeof v, v, sizeof v, fl);
        if (r != VK_SUCCESS || (!wait && !v[1])) return false;
        acc = timestamp ? static_cast<uint64_t>(static_cast<double>(v[0]) * g->props.limits.timestampPeriod) : acc + v[0];
    }
    q.result = (!timestamp && q.target == GL_ANY_SAMPLES_PASSED) ? (acc ? 1 : 0) : acc;
    q.ready  = true;
    PublishQuery(q);
    return true;
}

// --- frame timing ------------------------------------------------------------------------------
// The GPU time of a frame: from a timestamp written before its first command to one after its
// last (both in the frame's slot range). Includes gaps when a read-back submitted mid-frame.

void FrameTimestamp(bool end) {
    FrameRes& f    = Frame();
    uint32_t& slot = end ? f.gpuEnd : f.gpuStart;
    slot           = AllocQuerySlot(0, end);
    if (slot == ~0u) return;
    vkCmdWriteTimestamp2(Cmd(), end ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g->queryPools[0], slot);
}

void FrameTimeCollect(FrameRes& f) {
    const uint32_t a = f.gpuStart, b = f.gpuEnd;
    f.gpuStart = f.gpuEnd = ~0u;
    if (a == ~0u || b == ~0u) return;
    uint64_t t[2] = {0, 0};
    if (vkGetQueryPoolResults(g->dev, g->queryPools[0], a, 1, 8, &t[0], 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS ||
        vkGetQueryPoolResults(g->dev, g->queryPools[0], b, 1, 8, &t[1], 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS || t[1] <= t[0])
        return;
    const double ms = static_cast<double>(t[1] - t[0]) * g->props.limits.timestampPeriod * 1e-6;
    g->statGpuMs += ms;
    perf::FrameLog::Get().GpuFrame(f.logged, ms);
    ++g->statGpuFrames;
    if (se::JoinFile()) std::fprintf(se::JoinFile(), "G,%d,%.3f,%.3f\n", f.join, t[0] * static_cast<double>(g->props.limits.timestampPeriod) * 1e-6, t[1] * static_cast<double>(g->props.limits.timestampPeriod) * 1e-6);
}

void PrintFrameStats() {
    if (!g->statGpuFrames) return;
    std::printf("## vk frame: gpu avg %.2f ms (%llu frames), cpu waited for the gpu avg %.2f ms%c", g->statGpuMs / g->statGpuFrames,
                static_cast<unsigned long long>(g->statGpuFrames), g->statWaitFrames ? g->statWaitMs / g->statWaitFrames : 0.0, 10);
    std::fflush(stdout);
}

void FrameBegin() {
    // The fence for this slot has signalled. Never wait for an unavailable result or
    // leave it pointing into the next frame after recycling the pool.
    FrameRes& f = Frame();
    for (auto& [n, q] : g->queries)
        if (!q->ready && !q->slots.empty() && q->frame + kFrames <= g->frameSerial) {
            const uint32_t base = g->frameIndex * Ctx::kQueriesPerFrame;
            if (q->slots.front() < base || q->slots.front() >= base + Ctx::kQueriesPerFrame || QueryResult(*q, false)) continue;
            const bool timestamp = q->target == GL_TIMESTAMP;
            ++f.droppedQueries[timestamp ? 0 : 1];
            q->ready = true;
            q->result = timestamp ? 0 : 1;  // Missing occlusion data cannot hide a surface.
            PublishQuery(*q);
        }
    if (perf::FrameLog::On() && f.logged) {
        auto& log = perf::FrameLog::Get();
        log.CountOf(f.logged, "", "Vulkan timestamps", f.querySlotsUsed[0]);
        log.CountOf(f.logged, "", "Vulkan occlusion slots", f.querySlotsUsed[1]);
        if (f.droppedQueries[0]) log.CountOf(f.logged, "", "Vulkan timestamps dropped", f.droppedQueries[0]);
        if (f.droppedQueries[1]) log.CountOf(f.logged, "", "Vulkan occlusion slots dropped", f.droppedQueries[1]);
    }
    for (int i = 0; i < 2; ++i) {
        if (f.querySlotsUsed[i]) vkResetQueryPool(g->dev, g->queryPools[i], g->frameIndex * Ctx::kQueriesPerFrame, f.querySlotsUsed[i]);
        f.querySlotsUsed[i] = f.droppedQueries[i] = 0;
    }
}

}  // namespace se::vkgl
#endif
