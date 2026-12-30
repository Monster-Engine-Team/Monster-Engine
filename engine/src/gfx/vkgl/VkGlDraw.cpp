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

GLuint UnitTexture(int unit, VkImageViewType type) {
    if (unit < 0 || unit >= kMaxUnits) return 0;
    const State::Unit& u = g->st.units[unit];
    switch (type) {
        case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return u.tex2DArray;
        case VK_IMAGE_VIEW_TYPE_3D: return u.tex3D;
        case VK_IMAGE_VIEW_TYPE_CUBE: return u.texCube;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: return u.texCubeArray;
        default: return u.tex2D;
    }
}

// Buffers the program reads, brought up to date before any scope starts (a move into device memory
// records a copy, which cannot happen inside a scope).
void Prepare(Program& p) {
    ++p.uses;
    for (const Resource& r : p.resources) {
        if (r.kind == ResKind::Sampler) Dummy(r.viewType, r.shadow);  // made (an upload) before the scope, if new
        if (r.kind != ResKind::Ubo && r.kind != ResKind::Ssbo) continue;
        for (int slot : r.slot) {
            if (slot < 0 || slot >= kMaxBufferSlots) continue;
            const State::Indexed& ix = r.kind == ResKind::Ubo ? g->st.ubo[slot] : g->st.ssbo[slot];
            Buffer* b = ix.buf ? Buf(ix.buf) : nullptr;
            if (!b) continue;
            if (r.kind == ResKind::Ssbo) PinForWrite(*b);
            UseBuffer(*b);
        }
    }
    if (p.defaultBlock >= 0 && (p.uniformsDirty || p.uploadedFrame != g->frameSerial)) {
        Slice s = RingAlloc(p.uniforms.size(), g->props.limits.minUniformBufferOffsetAlignment);
        if (s.ptr) std::memcpy(s.ptr, p.uniforms.data(), p.uniforms.size());
        p.uploaded      = s;
        p.uploadedFrame = g->frameSerial;
        p.uniformsDirty = false;
    }
}

VkDescriptorSet AllocSet(VkDescriptorSetLayout layout) {
    FrameRes& f = Frame();
    for (;;) {
        if (f.descPoolCur < f.descPools.size()) {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool     = f.descPools[f.descPoolCur];
            ai.descriptorSetCount = 1;
            ai.pSetLayouts        = &layout;
            VkDescriptorSet set   = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(g->dev, &ai, &set) == VK_SUCCESS) return set;
            ++f.descPoolCur;
            continue;
        }
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2048},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1024},
        };
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets       = 2048;
        pi.poolSizeCount = 4;
        pi.pPoolSizes    = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(g->dev, &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
        f.descPools.push_back(pool);
        f.descPoolCur = f.descPools.size() - 1;
    }
}

bool BindDescriptors(Program& p, VkPipelineBindPoint point) {
    if (p.resources.empty()) return true;
    static std::vector<VkDescriptorImageInfo>  images;
    static std::vector<VkDescriptorBufferInfo> buffers;
    static std::vector<uint32_t>               dynOffsets;
    images.clear();
    buffers.clear();
    dynOffsets.clear();
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(reinterpret_cast<uint64_t>(p.setLayout));
    for (const Resource& r : p.resources) {
        for (uint32_t e = 0; e < r.count; ++e) {
            const int slot = r.slot[e];
            switch (r.kind) {
                case ResKind::Sampler: {
                    GLuint   n = UnitTexture(slot, r.viewType);
                    Texture* t = n ? Tex(n) : nullptr;
                    if (!t || !t->image || (r.shadow && !t->fmt.depth) || (r.viewType == VK_IMAGE_VIEW_TYPE_CUBE && t->layers < 6))
                        t = Tex(Dummy(r.viewType, r.shadow));
                    const GLuint smpObj = slot >= 0 && slot < kMaxUnits ? g->st.units[slot].sampler : 0;
                    VkDescriptorImageInfo ii{SamplerFor(*t, r.shadow, smpObj), SampleView(*t, r.viewType), VK_IMAGE_LAYOUT_GENERAL};
                    images.push_back(ii);
                    mix(reinterpret_cast<uint64_t>(ii.imageView));
                    mix(reinterpret_cast<uint64_t>(ii.sampler));
                    break;
                }
                case ResKind::Image: {
                    VkDescriptorImageInfo ii{VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
                    if (slot >= 0 && slot < kMaxImageUnits) {
                        const State::ImageUnit& iu = g->st.images[slot];
                        if (Texture* t = iu.tex ? Tex(iu.tex) : nullptr) {
                            VkFormat         vf  = FormatFor(iu.format).vk;
                            const bool       is3 = t->target == GL_TEXTURE_3D;
                            VkImageViewType  vt  = r.viewType;
                            uint32_t base = 0, count = 1;
                            if (vt == VK_IMAGE_VIEW_TYPE_3D) count = 1;
                            else if (iu.layered) count = is3 ? std::max(t->depth >> iu.level, 1u) : t->layers;
                            else base = static_cast<uint32_t>(iu.layer);
                            if (vt == VK_IMAGE_VIEW_TYPE_3D && !is3) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
                            ii.imageView = View(*t, vt, static_cast<uint32_t>(iu.level), 1, base, count, vf);
                        }
                    }
                    if (!ii.imageView) {
                        LogOnce("image unit " + std::to_string(slot) + " empty for " + r.name + ": dispatch skipped");
                        return false;
                    }
                    images.push_back(ii);
                    mix(reinterpret_cast<uint64_t>(ii.imageView));
                    break;
                }
                case ResKind::Ubo:
                case ResKind::Ssbo: {
                    const State::Indexed* ix = slot >= 0 && slot < kMaxBufferSlots
                                                   ? (r.kind == ResKind::Ubo ? &g->st.ubo[slot] : &g->st.ssbo[slot]) : nullptr;
                    Buffer* b = ix && ix->buf ? Buf(ix->buf) : nullptr;
                    VkDescriptorBufferInfo bi{};
                    uint32_t               off = 0;
                    if (b && b->cur.buf) {
                        const VkDeviceSize range = ix->size > 0 ? static_cast<VkDeviceSize>(ix->size) : b->size - ix->offset;
                        bi  = {b->cur.buf, 0, std::max<VkDeviceSize>(range, 4)};
                        off = static_cast<uint32_t>(b->cur.offset + ix->offset);
                        if (r.kind == ResKind::Ubo) bi.range = std::min<VkDeviceSize>(bi.range, g->props.limits.maxUniformBufferRange);
                    } else {
                        Slice s = RingAlloc(256, 256);
                        std::memset(s.ptr, 0, 256);
                        bi  = {s.buf, 0, 256};
                        off = static_cast<uint32_t>(s.offset);
                    }
                    buffers.push_back(bi);
                    dynOffsets.push_back(off);
                    mix(reinterpret_cast<uint64_t>(bi.buffer));
                    mix(bi.range);
                    break;
                }
                case ResKind::DefaultBlock: {
                    VkDescriptorBufferInfo bi{p.uploaded.buf, 0, std::max<VkDeviceSize>(p.uniforms.size(), 16)};
                    buffers.push_back(bi);
                    dynOffsets.push_back(static_cast<uint32_t>(p.uploaded.offset));
                    mix(reinterpret_cast<uint64_t>(bi.buffer));
                    mix(bi.range);
                    break;
                }
            }
        }
    }
    FrameRes&       f   = Frame();
    VkDescriptorSet set = VK_NULL_HANDLE;
    auto            it  = f.sets.find(h);
    if (it != f.sets.end()) set = it->second;
    else {
        set = AllocSet(p.setLayout);
        if (!set) return false;
        std::vector<VkWriteDescriptorSet> writes;
        size_t ii = 0, bi = 0;
        for (const Resource& r : p.resources) {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet          = set;
            w.dstBinding      = r.binding;
            w.descriptorCount = r.count;
            w.descriptorType  = r.type;
            if (r.kind == ResKind::Sampler || r.kind == ResKind::Image) {
                w.pImageInfo = &images[ii];
                ii += r.count;
            } else {
                w.pBufferInfo = &buffers[bi];
                bi += r.count;
            }
            writes.push_back(w);
        }
        vkUpdateDescriptorSets(g->dev, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        f.sets[h] = set;
    }
    // The same set with the same offsets, already bound in this command buffer: nothing to do.
    struct Bound {
        uint64_t              submit = 0;
        VkPipelineLayout      layout = VK_NULL_HANDLE;
        VkDescriptorSet       set    = VK_NULL_HANDLE;
        std::vector<uint32_t> offsets;
    };
    static Bound bound[2];
    Bound&       b = bound[point == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0];
    if (b.submit == g->submitSerial && b.layout == p.layout && b.set == set && b.offsets == dynOffsets) return true;
    vkCmdBindDescriptorSets(Cmd(), point, p.layout, 0, 1, &set, static_cast<uint32_t>(dynOffsets.size()), dynOffsets.data());
    b.submit  = g->submitSerial;
    b.layout  = p.layout;
    b.set     = set;
    b.offsets = dynOffsets;
    return true;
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
        for (uint32_t i = 0; i < n; ++i) {
            if (k.hadStorage[i]) {
                Buffer& b = *k.buffers[i];
                UseBuffer(b);  // may move it to a new ring slice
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

uint32_t AllocQuerySlot(int pool) {
    FrameRes& f = Frame();
    if (f.querySlotsUsed[pool] >= Ctx::kQueriesPerFrame) {
        LogOnce("more than 2048 queries in a frame");
        return ~0u;
    }
    return g->frameIndex * Ctx::kQueriesPerFrame + f.querySlotsUsed[pool]++;
}

void OpenOcclusion() {
    auto it = g->queries.find(g->st.activeOcclusion);
    if (it == g->queries.end()) return;
    const uint32_t slot = AllocQuerySlot(1);
    if (slot == ~0u) return;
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
    MarkWritten();
    if (overdraw::Counting()) overdraw::ScopeEnded();
}

bool EnsureScope() {
    Framebuffer* fb = Fb(g->st.drawFb);
    if (!fb) return false;
    if (g->scope.active && g->scope.fb == g->st.drawFb && g->scope.generation == fb->generation) return true;
    EndScope();
    VkRenderingAttachmentInfo colors[kMaxDrawBuffers];
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    uint32_t w = ~0u, h = ~0u, layers = 1;
    Scope    sc;
    auto view = [&](const Attachment& a, Texture*& t) -> VkImageView {
        t = a.tex ? Tex(a.tex) : nullptr;
        if (!t || !t->image) return VK_NULL_HANDLE;
        const uint32_t lw = std::max(t->width >> a.level, 1u), lh = std::max(t->height >> a.level, 1u);
        w = std::min(w, lw);
        h = std::min(h, lh);
        if (a.layered) {
            const uint32_t n = t->target == GL_TEXTURE_3D ? std::max(t->depth >> a.level, 1u) : t->layers;
            layers = std::max(layers, n);
            return View(*t, VK_IMAGE_VIEW_TYPE_2D_ARRAY, a.level, 1, 0, n);
        }
        return View(*t, VK_IMAGE_VIEW_TYPE_2D, a.level, 1, static_cast<uint32_t>(a.layer), 1);
    };
    for (int i = 0; i < fb->numDrawBuffers && i < kMaxDrawBuffers; ++i) {
        colors[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        const GLenum db  = fb->drawBuffers[i];
        int          idx = -1;
        if (g->st.drawFb == 0) idx = (db == GL_BACK || db == GL_FRONT || db == GL_BACK_LEFT || db == GL_FRONT_LEFT) ? 0 : -1;
        else if (db >= GL_COLOR_ATTACHMENT0 && db < GL_COLOR_ATTACHMENT0 + kMaxDrawBuffers) idx = static_cast<int>(db - GL_COLOR_ATTACHMENT0);
        Texture* t = nullptr;
        if (idx >= 0) colors[i].imageView = view(fb->color[idx], t);
        if (colors[i].imageView) {
            colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            colors[i].loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
            colors[i].storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
            sc.colorPresent[i]    = true;
            sc.colorIsInt[i]      = t->fmt.kind != 0;
        }
        sc.colorCount = i + 1;
    }
    Texture* dt = nullptr;
    if (fb->depth.tex) {
        depth.imageView = view(fb->depth, dt);
        if (depth.imageView) {
            // A depth-stencil image needs a view of both aspects to render into.
            if (dt->fmt.stencil) {
                depth.imageView = fb->depth.layered ? View(*dt, VK_IMAGE_VIEW_TYPE_2D_ARRAY, fb->depth.level, 1, 0, dt->layers, VK_FORMAT_UNDEFINED, dt->fmt.aspect)
                                                    : View(*dt, VK_IMAGE_VIEW_TYPE_2D, fb->depth.level, 1, fb->depth.layer, 1, VK_FORMAT_UNDEFINED, dt->fmt.aspect);
            }
            depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            depth.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
            depth.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
            sc.hasDepth       = true;
            if (dt->fmt.stencil) {
                stencil           = depth;
                sc.hasStencil     = true;
            }
        }
    }
    if (w == ~0u) {
        LogOnce("draw into a framebuffer with no attachments skipped");
        return false;
    }
    Barrier();
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea           = {{0, 0}, {w, h}};
    ri.layerCount           = layers;
    ri.colorAttachmentCount = static_cast<uint32_t>(sc.colorCount);
    ri.pColorAttachments    = colors;
    ri.pDepthAttachment     = sc.hasDepth ? &depth : nullptr;
    ri.pStencilAttachment   = sc.hasStencil ? &stencil : nullptr;
    TallyTarget(w, h);
    vkCmdBeginRendering(Cmd(), &ri);
    if (g->tracing) {
        TraceFlush();
        std::string cs;
        for (int i = 0; i < fb->numDrawBuffers && i < kMaxDrawBuffers; ++i) {
            const GLenum db = fb->drawBuffers[i];
            const int    ci = g->st.drawFb == 0 ? 0 : static_cast<int>(db) - GL_COLOR_ATTACHMENT0;
            if (db == GL_NONE || ci < 0 || ci >= kMaxDrawBuffers) { cs += "[none] "; continue; }
            const Attachment& a = fb->color[ci];
            cs += "[" + TexDesc(a.tex) + " l" + std::to_string(a.level) + (a.layered ? " layered" : " layer " + std::to_string(a.layer)) + "] ";
        }
        Trace("scope fb %u area %ux%u layers %u viewport %d,%d %dx%d colors %s depth %s", g->st.drawFb, w, h, layers,
              g->st.viewport[0], g->st.viewport[1], g->st.viewport[2], g->st.viewport[3], cs.c_str(),
              fb->depth.tex ? TexDesc(fb->depth.tex).c_str() : "-");
    }
    static uint32_t scopes = 0;
    sc.active     = true;
    sc.serial     = ++scopes;
    sc.fb         = g->st.drawFb;
    sc.generation = fb->generation;
    sc.width      = w;
    sc.height     = h;
    sc.layers     = layers;
    g->scope      = sc;
    g->dynDirty   = true;
    MarkWritten();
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

// `measured`: with the GPU's own count of what it runs.
bool Record(Program& p, const DrawCall& d, bool measured = false) {
    { SectionTimer t(0); Prepare(p); }
    if (d.commands) UseBuffer(*d.commands);
    if (d.indices) UseBuffer(*d.indices);
    {
        SectionTimer t(1);
        if (!EnsureScope()) return false;
    }
    if (g->tracing) TraceDraw(g->st.program, p);
    { SectionTimer t(2); ApplyState(d.mode); }
    { SectionTimer t(3); BindGraphicsShaders(p); }
    { SectionTimer t(4); BindVertexInput(p); }
    {
        SectionTimer t(5);
        if (!BindDescriptors(p, VK_PIPELINE_BIND_POINT_GRAPHICS)) return false;
    }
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
    Barrier(true);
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
    VkCommandBuffer c = Cmd();
    if (!BindCompute(p)) return;
    if (cmd) vkCmdDispatchIndirect(c, cmd->cur.buf, cmd->cur.offset + static_cast<VkDeviceSize>(offset));
    else vkCmdDispatch(c, x, y, z);
    if (g->overlap) g->overlapWritten = true;
    else MarkWritten();
}

void Clear(GLbitfield mask) {
    if (!EnsureScope()) return;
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
    if (!value || !EnsureScope()) return;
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
    if (q.slots.empty()) {  // nothing drawn while it ran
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
    slot           = AllocQuerySlot(0);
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
    // The slot range of the frame now reused: results still unread are read before it is reset.
    for (auto& [n, q] : g->queries)
        if (!q->ready && !q->slots.empty() && q->frame + kFrames <= g->frameSerial) {
            const uint32_t base = g->frameIndex * Ctx::kQueriesPerFrame;
            if (q->slots.front() >= base && q->slots.front() < base + Ctx::kQueriesPerFrame) QueryResult(*q, true);
        }
    FrameRes& f = Frame();
    for (int i = 0; i < 2; ++i) {
        if (f.querySlotsUsed[i]) vkResetQueryPool(g->dev, g->queryPools[i], g->frameIndex * Ctx::kQueriesPerFrame, f.querySlotsUsed[i]);
        f.querySlotsUsed[i] = 0;
    }
}

}  // namespace se::vkgl
#endif
