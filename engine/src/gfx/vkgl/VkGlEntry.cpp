// The GL entry points glad receives when the Vulkan backend is on: each one keeps GL's semantics on
// top of the objects and state in VkGlCore.h. Functions the engine never calls resolve to a trap
// that logs the name once, so a missing one shows up in the log instead of as a crash.
#if SE_HAS_VULKAN
#include "engine/renderer/GpuMarks.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "engine/perf/CallSites.h"
#include "engine/perf/FrameLog.h"
#include "VkGlCore.h"
#include "VkGlOverdraw.h"
#include "engine/gfx/Overdraw.h"
#include "VkGlQueue.h"
#include "engine/Log.h"

#ifndef GL_TEXTURE_MAX_ANISOTROPY
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY
#define GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF
#endif

namespace se::vkgl {

namespace {

std::unordered_set<GLuint> g_deletedShaders;  // deleted while attached: freed on detach
std::string                g_version, g_renderer;
const char* const          kExtensions[] = {"GL_ARB_texture_filter_anisotropic", "GL_EXT_texture_filter_anisotropic"};
std::unordered_map<GLenum, GLuint> g_otherBuffers;  // copy, indirect and other binding points

// The program in use, kept from the last lookup (every glUniform asks for it); forgotten when a
// program is deleted.
GLuint   g_curName    = 0;
Program* g_curProgram = nullptr;

Program* CurProgram() {
    if (g_curProgram && g_curName == g->st.program) return g_curProgram;
    auto it = g->programs.find(g->st.program);
    g_curName    = g->st.program;
    g_curProgram = it == g->programs.end() ? nullptr : it->second.get();
    return g_curProgram;
}

GLuint* BufferBinding(GLenum target) {
    switch (target) {
        case GL_ARRAY_BUFFER: return &g->st.arrayBuffer;
        case GL_ELEMENT_ARRAY_BUFFER: {
            VertexArray* va = Vao(g->st.vao);
            return va ? &va->elementBuffer : nullptr;
        }
        case GL_UNIFORM_BUFFER: return &g->st.genericUbo;
        case GL_SHADER_STORAGE_BUFFER: return &g->st.genericSsbo;
        case GL_PIXEL_UNPACK_BUFFER: return &g->st.pixelUnpackBuffer;
        default: return &g_otherBuffers[target];
    }
}

Buffer* BoundBuffer(GLenum target) {
    GLuint* b = BufferBinding(target);
    return b && *b ? Buf(*b) : nullptr;
}

Buffer& EnsureBuffer(GLuint name) {
    auto& b = g->buffers[name];
    if (!b) b = std::make_unique<Buffer>();
    return *b;
}

Framebuffer* TargetFb(GLenum target) {
    return Fb(target == GL_READ_FRAMEBUFFER ? g->st.readFb : g->st.drawFb);
}

Attachment* AttachPoint(GLenum target, GLenum attachment) {
    const GLuint name = target == GL_READ_FRAMEBUFFER ? g->st.readFb : g->st.drawFb;
    if (name == 0) return nullptr;
    Framebuffer* fb = Fb(name);
    if (!fb) return nullptr;
    fb->generation++;
    if (attachment >= GL_COLOR_ATTACHMENT0 && attachment < GL_COLOR_ATTACHMENT0 + kMaxDrawBuffers)
        return &fb->color[attachment - GL_COLOR_ATTACHMENT0];
    if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_DEPTH_STENCIL_ATTACHMENT) return &fb->depth;
    LogOnce("framebuffer attachment " + std::to_string(attachment));
    return nullptr;
}

int ClientBytes(GLenum format, GLenum type) {
    int n = 4;
    switch (format) {
        case GL_RED: case GL_RED_INTEGER: case GL_DEPTH_COMPONENT: case GL_STENCIL_INDEX: n = 1; break;
        case GL_RG: case GL_RG_INTEGER: n = 2; break;
        case GL_RGB: case GL_BGR: case GL_RGB_INTEGER: n = 3; break;
        case GL_DEPTH_STENCIL: return 4;
        default: n = 4; break;
    }
    switch (type) {
        case GL_UNSIGNED_BYTE: case GL_BYTE: return n;
        case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2 * n;
        case GL_UNSIGNED_INT_10F_11F_11F_REV: case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_24_8: return 4;
        default: return 4 * n;
    }
}

void SetCap(State& s, GLenum cap, bool on) {
    switch (cap) {
        case GL_BLEND: s.blend = on; break;
        case GL_CULL_FACE: s.cull = on; break;
        case GL_DEPTH_TEST: s.depthTest = on; break;
        case GL_POLYGON_OFFSET_FILL: s.polyOffsetFill = on; break;
        case GL_SCISSOR_TEST: s.scissorTest = on; break;
        case GL_DEPTH_CLAMP: s.depthClamp = on; if (on) LogOnce("GL_DEPTH_CLAMP"); break;
        case GL_STENCIL_TEST: s.stencilTest = on; if (on) LogOnce("stencil test"); break;
        case GL_PRIMITIVE_RESTART: if (on) LogOnce("GL_PRIMITIVE_RESTART"); break;
        case GL_TEXTURE_CUBE_MAP_SEAMLESS:  // always seamless in Vulkan
        case GL_MULTISAMPLE:
        case GL_DEBUG_OUTPUT:
        case GL_DEBUG_OUTPUT_SYNCHRONOUS:
        case GL_PROGRAM_POINT_SIZE:
        case GL_DITHER:
            break;
        case GL_FRAMEBUFFER_SRGB: if (on) LogOnce("GL_FRAMEBUFFER_SRGB"); break;
        default: LogOnce("glEnable/glDisable of " + std::to_string(cap)); break;
    }
}

bool GetCap(const State& s, GLenum cap) {
    switch (cap) {
        case GL_BLEND: return s.blend;
        case GL_CULL_FACE: return s.cull;
        case GL_DEPTH_TEST: return s.depthTest;
        case GL_POLYGON_OFFSET_FILL: return s.polyOffsetFill;
        case GL_SCISSOR_TEST: return s.scissorTest;
        case GL_DEPTH_CLAMP: return s.depthClamp;
        case GL_STENCIL_TEST: return s.stencilTest;
        case GL_TEXTURE_CUBE_MAP_SEAMLESS: return true;
        default: return false;
    }
}

GLuint UnitBinding(const State& s, GLenum pname) {
    const State::Unit& u = s.units[s.activeUnit];
    switch (pname) {
        case GL_TEXTURE_BINDING_2D: return u.tex2D;
        case GL_TEXTURE_BINDING_2D_ARRAY: return u.tex2DArray;
        case GL_TEXTURE_BINDING_3D: return u.tex3D;
        case GL_TEXTURE_BINDING_CUBE_MAP: return u.texCube;
        case GL_TEXTURE_BINDING_CUBE_MAP_ARRAY: return u.texCubeArray;
        default: return u.sampler;
    }
}

// What GL_COMPRESSED_TEXTURE_FORMATS lists on a device that has them.
constexpr GLint kBlockFormats[] = {GL_COMPRESSED_RGBA_BPTC_UNORM, GL_COMPRESSED_RG_RGTC2, GL_COMPRESSED_RED_RGTC1};

// glGetIntegerv; false when the name is unknown.
bool GetInts(const State& s, GLenum pname, GLint* v) {
    const VkPhysicalDeviceLimits&    l = g->props.limits;
    switch (pname) {
        case GL_MAJOR_VERSION: v[0] = 4; return true;
        case GL_MINOR_VERSION: v[0] = 6; return true;
        case GL_NUM_EXTENSIONS: v[0] = static_cast<GLint>(std::size(kExtensions)); return true;
        case GL_CONTEXT_PROFILE_MASK: v[0] = GL_CONTEXT_CORE_PROFILE_BIT; return true;
        case GL_CONTEXT_FLAGS: v[0] = 0; return true;
        case GL_MAX_TEXTURE_SIZE: v[0] = static_cast<GLint>(l.maxImageDimension2D); return true;
        case GL_MAX_3D_TEXTURE_SIZE: v[0] = static_cast<GLint>(l.maxImageDimension3D); return true;
        case GL_MAX_CUBE_MAP_TEXTURE_SIZE: v[0] = static_cast<GLint>(l.maxImageDimensionCube); return true;
        case GL_MAX_ARRAY_TEXTURE_LAYERS: v[0] = static_cast<GLint>(l.maxImageArrayLayers); return true;
        case GL_MAX_TEXTURE_IMAGE_UNITS:
        case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
        case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: v[0] = kMaxUnits; return true;
        case GL_MAX_IMAGE_UNITS: v[0] = kMaxImageUnits; return true;
        case GL_MAX_UNIFORM_BUFFER_BINDINGS:
        case GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS: v[0] = kMaxBufferSlots; return true;
        case GL_MAX_UNIFORM_BLOCK_SIZE: v[0] = static_cast<GLint>(std::min<uint32_t>(l.maxUniformBufferRange, 0x7FFFFFFF)); return true;
        case GL_MAX_SHADER_STORAGE_BLOCK_SIZE: v[0] = static_cast<GLint>(std::min<uint32_t>(l.maxStorageBufferRange, 0x7FFFFFFF)); return true;
        case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT: v[0] = static_cast<GLint>(l.minUniformBufferOffsetAlignment); return true;
        case GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT: v[0] = static_cast<GLint>(l.minStorageBufferOffsetAlignment); return true;
        case GL_NUM_COMPRESSED_TEXTURE_FORMATS: v[0] = g->blockTextures ? static_cast<GLint>(std::size(kBlockFormats)) : 0; return true;
        case GL_COMPRESSED_TEXTURE_FORMATS:
            if (g->blockTextures) std::copy(std::begin(kBlockFormats), std::end(kBlockFormats), v);
            return true;
        case GL_MAX_DRAW_BUFFERS:
        case GL_MAX_COLOR_ATTACHMENTS: v[0] = kMaxDrawBuffers; return true;
        case GL_MAX_VERTEX_ATTRIBS: v[0] = kMaxAttribs; return true;
        case GL_MAX_SAMPLES: v[0] = 1; return true;
        case GL_MAX_VIEWPORT_DIMS: v[0] = static_cast<GLint>(l.maxViewportDimensions[0]); v[1] = static_cast<GLint>(l.maxViewportDimensions[1]); return true;
        case GL_MAX_RENDERBUFFER_SIZE: v[0] = static_cast<GLint>(l.maxFramebufferWidth); return true;
        case GL_MAX_COMPUTE_SHARED_MEMORY_SIZE: v[0] = static_cast<GLint>(l.maxComputeSharedMemorySize); return true;
        case GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS: v[0] = static_cast<GLint>(l.maxComputeWorkGroupInvocations); return true;
        case GL_ACTIVE_TEXTURE: v[0] = static_cast<GLint>(GL_TEXTURE0 + s.activeUnit); return true;
        case GL_TEXTURE_BINDING_2D:
        case GL_TEXTURE_BINDING_2D_ARRAY:
        case GL_TEXTURE_BINDING_3D:
        case GL_TEXTURE_BINDING_CUBE_MAP:
        case GL_TEXTURE_BINDING_CUBE_MAP_ARRAY:
        case GL_SAMPLER_BINDING: v[0] = static_cast<GLint>(UnitBinding(s, pname)); return true;
        case GL_ARRAY_BUFFER_BINDING: v[0] = static_cast<GLint>(s.arrayBuffer); return true;
        case GL_ELEMENT_ARRAY_BUFFER_BINDING: { VertexArray* va = Vao(s.vao); v[0] = va ? static_cast<GLint>(va->elementBuffer) : 0; return true; }
        case GL_UNIFORM_BUFFER_BINDING: v[0] = static_cast<GLint>(s.genericUbo); return true;
        case GL_SHADER_STORAGE_BUFFER_BINDING: v[0] = static_cast<GLint>(s.genericSsbo); return true;
        case GL_PIXEL_UNPACK_BUFFER_BINDING: v[0] = static_cast<GLint>(s.pixelUnpackBuffer); return true;
        case GL_PIXEL_PACK_BUFFER_BINDING: v[0] = 0; return true;
        case GL_VERTEX_ARRAY_BINDING: v[0] = static_cast<GLint>(s.vao); return true;
        case GL_CURRENT_PROGRAM: v[0] = static_cast<GLint>(s.program); return true;
        case GL_FRAMEBUFFER_BINDING: v[0] = static_cast<GLint>(s.drawFb); return true;  // == GL_DRAW_FRAMEBUFFER_BINDING
        case GL_READ_FRAMEBUFFER_BINDING: v[0] = static_cast<GLint>(s.readFb); return true;
        case GL_RENDERBUFFER_BINDING: v[0] = static_cast<GLint>(s.renderbuffer); return true;
        case GL_DRAW_BUFFER: case GL_DRAW_BUFFER0: { Framebuffer* fb = Fb(s.drawFb); v[0] = fb && fb->numDrawBuffers ? static_cast<GLint>(fb->drawBuffers[0]) : GL_NONE; return true; }
        case GL_READ_BUFFER: { Framebuffer* fb = Fb(s.readFb); v[0] = fb ? static_cast<GLint>(fb->readBuffer) : GL_NONE; return true; }
        case GL_VIEWPORT: std::copy(s.viewport, s.viewport + 4, v); return true;
        case GL_SCISSOR_BOX: std::copy(s.scissor, s.scissor + 4, v); return true;
        case GL_BLEND_SRC_RGB: v[0] = static_cast<GLint>(s.blendSrcRGB); return true;
        case GL_BLEND_DST_RGB: v[0] = static_cast<GLint>(s.blendDstRGB); return true;
        case GL_BLEND_SRC_ALPHA: v[0] = static_cast<GLint>(s.blendSrcA); return true;
        case GL_BLEND_DST_ALPHA: v[0] = static_cast<GLint>(s.blendDstA); return true;
        case GL_BLEND_EQUATION_RGB: v[0] = static_cast<GLint>(s.blendEqRGB); return true;
        case GL_BLEND_EQUATION_ALPHA: v[0] = static_cast<GLint>(s.blendEqA); return true;
        case GL_DEPTH_FUNC: v[0] = static_cast<GLint>(s.depthFunc); return true;
        case GL_DEPTH_WRITEMASK: v[0] = s.depthWrite; return true;
        case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; ++i) v[i] = s.colorMask[i]; return true;
        case GL_CULL_FACE_MODE: v[0] = static_cast<GLint>(s.cullFace); return true;
        case GL_FRONT_FACE: v[0] = static_cast<GLint>(s.frontFace); return true;
        case GL_POLYGON_MODE: v[0] = v[1] = static_cast<GLint>(s.polygonMode); return true;
        case GL_UNPACK_ALIGNMENT: v[0] = s.unpackAlignment; return true;
        case GL_PACK_ALIGNMENT: v[0] = s.packAlignment; return true;
        case GL_UNPACK_ROW_LENGTH: v[0] = s.unpackRowLength; return true;
        case GL_CLIP_ORIGIN: v[0] = GL_LOWER_LEFT; return true;
        case GL_CLIP_DEPTH_MODE: v[0] = GL_NEGATIVE_ONE_TO_ONE; return true;
        case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_SCISSOR_TEST: case GL_STENCIL_TEST:
            v[0] = GetCap(s, pname); return true;
        case 0x9047:  // GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX
        case 0x9048:  // GPU_MEMORY_INFO_TOTAL_AVAILABLE_MEMORY_NVX
        case 0x9049: {  // GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX (all in KiB)
            VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
            vmaGetHeapBudgets(g->vma, budgets);
            const VkPhysicalDeviceMemoryProperties* mp = nullptr;
            vmaGetMemoryProperties(g->vma, &mp);
            uint64_t total = 0, avail = 0;
            for (uint32_t i = 0; mp && i < mp->memoryHeapCount; ++i)
                if (mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                    total += mp->memoryHeaps[i].size;
                    avail += budgets[i].budget > budgets[i].usage ? budgets[i].budget - budgets[i].usage : 0;
                }
            v[0] = static_cast<GLint>((pname == 0x9049 ? avail : total) / 1024);
            return true;
        }
        default: return false;
    }
}

bool GetFloats(const State& s, GLenum pname, GLfloat* v) {
    switch (pname) {
        case GL_MAX_TEXTURE_MAX_ANISOTROPY: v[0] = g->maxAniso; return true;
        case GL_COLOR_CLEAR_VALUE: std::copy(s.clearColor, s.clearColor + 4, v); return true;
        case GL_DEPTH_CLEAR_VALUE: v[0] = s.clearDepth; return true;
        case GL_LINE_WIDTH: v[0] = s.lineWidth; return true;
        case GL_POLYGON_OFFSET_FACTOR: v[0] = s.polyFactor; return true;
        case GL_POLYGON_OFFSET_UNITS: v[0] = s.polyUnits; return true;
        case GL_ALIASED_LINE_WIDTH_RANGE:
        case GL_SMOOTH_LINE_WIDTH_RANGE: v[0] = g->props.limits.lineWidthRange[0]; v[1] = g->props.limits.lineWidthRange[1]; return true;
        case GL_MAX_TEXTURE_LOD_BIAS: v[0] = g->props.limits.maxSamplerLodBias; return true;
        default: {
            GLint iv[4] = {0, 0, 0, 0};
            if (!GetInts(s, pname, iv)) return false;
            for (int i = 0; i < 4; ++i) v[i] = static_cast<GLfloat>(iv[i]);
            return true;
        }
    }
}

void TexParam(GLenum target, GLenum pname, const GLfloat* f, const GLint* iv) {
    Texture* t = BoundTexture(target);
    if (!t) return;
    const GLint   i = iv ? iv[0] : static_cast<GLint>(f[0]);
    const GLfloat x = f ? f[0] : static_cast<GLfloat>(iv[0]);
    SamplerState& s = t->sampler;
    switch (pname) {
        case GL_TEXTURE_MIN_FILTER: s.minFilter = static_cast<GLenum>(i); break;
        case GL_TEXTURE_MAG_FILTER: s.magFilter = static_cast<GLenum>(i); break;
        case GL_TEXTURE_WRAP_S: s.wrapS = static_cast<GLenum>(i); break;
        case GL_TEXTURE_WRAP_T: s.wrapT = static_cast<GLenum>(i); break;
        case GL_TEXTURE_WRAP_R: s.wrapR = static_cast<GLenum>(i); break;
        case GL_TEXTURE_COMPARE_MODE: s.compareMode = static_cast<GLenum>(i); break;
        case GL_TEXTURE_COMPARE_FUNC: s.compareFunc = static_cast<GLenum>(i); break;
        case GL_TEXTURE_MAX_ANISOTROPY: s.maxAniso = x; break;
        case GL_TEXTURE_LOD_BIAS: s.lodBias = x; break;
        case GL_TEXTURE_MIN_LOD: s.minLod = x; break;
        case GL_TEXTURE_MAX_LOD: s.maxLod = x; break;
        case GL_TEXTURE_BASE_LEVEL: t->baseLevel = i; break;
        case GL_TEXTURE_MAX_LEVEL: t->maxLevel = i; break;
        case GL_TEXTURE_BORDER_COLOR:
            for (int k = 0; k < 4; ++k) s.border[k] = f ? f[k] : static_cast<float>(iv[k]);
            break;
        default: LogOnce("glTexParameter " + std::to_string(pname)); break;
    }
}

// --- entry points --------------------------------------------------------------------------------

// Strings and errors.
const GLubyte* APIENTRY X_glGetString(GLenum name) {
    switch (name) {
        case GL_VENDOR: return reinterpret_cast<const GLubyte*>("Monster Engine vkgl");
        case GL_RENDERER: return reinterpret_cast<const GLubyte*>(g_renderer.c_str());
        case GL_VERSION: return reinterpret_cast<const GLubyte*>(g_version.c_str());
        case GL_SHADING_LANGUAGE_VERSION: return reinterpret_cast<const GLubyte*>("4.60");
        default: return reinterpret_cast<const GLubyte*>("");
    }
}
const GLubyte* APIENTRY X_glGetStringi(GLenum name, GLuint i) {
    if (name == GL_EXTENSIONS && i < std::size(kExtensions)) return reinterpret_cast<const GLubyte*>(kExtensions[i]);
    return nullptr;
}
GLenum APIENTRY X_glGetError() { return GL_NO_ERROR; }
void APIENTRY X_glDebugMessageCallback(GLDEBUGPROC, const void*) {}
void APIENTRY X_glDebugMessageControl(GLenum, GLenum, GLenum, GLsizei, const GLuint*, GLboolean) {}
void APIENTRY X_glObjectLabel(GLenum identifier, GLuint name, GLsizei length, const GLchar* label) {
    if (identifier != GL_PROGRAM || !label) return;
    auto it = g->programs.find(name);
    if (it == g->programs.end()) return;
    it->second->label.assign(label, length < 0 ? std::strlen(label) : static_cast<size_t>(length));
    perf::FrameLog::Get().Note("shader made: " + it->second->label);
}
void APIENTRY X_glPushDebugGroup(GLenum, GLuint, GLsizei, const GLchar*) {}
void APIENTRY X_glPopDebugGroup() {}
void APIENTRY X_glFinish() { Flush(true); }
void APIENTRY X_glFlush() { Flush(false); }
void APIENTRY X_glHint(GLenum, GLenum) {}

// State queries.
void APIENTRY X_glGetIntegerv(GLenum pname, GLint* v) {
    if (!v) return;
    if (!GetInts(g->st, pname, v)) {
        LogOnce("glGetIntegerv " + std::to_string(pname));
        v[0] = 0;
    }
}
void APIENTRY X_glGetFloatv(GLenum pname, GLfloat* v) {
    if (!v) return;
    if (!GetFloats(g->st, pname, v)) {
        LogOnce("glGetFloatv " + std::to_string(pname));
        v[0] = 0;
    }
}
void APIENTRY X_glGetBooleanv(GLenum pname, GLboolean* v) {
    if (!v) return;
    GLint iv[4] = {0, 0, 0, 0};
    if (!GetInts(g->st, pname, iv)) LogOnce("glGetBooleanv " + std::to_string(pname));
    const int n = pname == GL_COLOR_WRITEMASK ? 4 : 1;
    for (int i = 0; i < n; ++i) v[i] = iv[i] ? GL_TRUE : GL_FALSE;
}
GLboolean APIENTRY X_glIsEnabled(GLenum cap) { return GetCap(g->st, cap) ? GL_TRUE : GL_FALSE; }
void APIENTRY X_glEnable(GLenum cap) { SetCap(g->st, cap, true); }
void APIENTRY X_glDisable(GLenum cap) { SetCap(g->st, cap, false); }

// Fixed-function state.
void APIENTRY X_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    GLint* v = g->st.viewport;
    v[0] = x; v[1] = y; v[2] = w; v[3] = h;
}
void APIENTRY X_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    GLint* v = g->st.scissor;
    v[0] = x; v[1] = y; v[2] = w; v[3] = h;
}
void APIENTRY X_glBlendFunc(GLenum s, GLenum d) {
    g->st.blendSrcRGB = g->st.blendSrcA = s;
    g->st.blendDstRGB = g->st.blendDstA = d;
}
void APIENTRY X_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    g->st.blendSrcRGB = sr; g->st.blendDstRGB = dr; g->st.blendSrcA = sa; g->st.blendDstA = da;
}
void APIENTRY X_glBlendEquation(GLenum e) { g->st.blendEqRGB = g->st.blendEqA = e; }
void APIENTRY X_glBlendEquationSeparate(GLenum rgb, GLenum a) { g->st.blendEqRGB = rgb; g->st.blendEqA = a; }
void APIENTRY X_glColorMask(GLboolean r, GLboolean gr, GLboolean b, GLboolean a) {
    bool* m = g->st.colorMask;
    m[0] = r; m[1] = gr; m[2] = b; m[3] = a;
}
void APIENTRY X_glDepthFunc(GLenum f) { g->st.depthFunc = f; }
void APIENTRY X_glDepthMask(GLboolean on) { g->st.depthWrite = on; }
void APIENTRY X_glCullFace(GLenum f) { g->st.cullFace = f; }
void APIENTRY X_glFrontFace(GLenum f) { g->st.frontFace = f; }
void APIENTRY X_glPolygonMode(GLenum, GLenum mode) { g->st.polygonMode = mode; }
void APIENTRY X_glPolygonOffset(GLfloat factor, GLfloat units) { g->st.polyFactor = factor; g->st.polyUnits = units; }
void APIENTRY X_glLineWidth(GLfloat w) { g->st.lineWidth = w; }
void APIENTRY X_glClearColor(GLfloat r, GLfloat gr, GLfloat b, GLfloat a) {
    float* c = g->st.clearColor;
    c[0] = r; c[1] = gr; c[2] = b; c[3] = a;
}
void APIENTRY X_glClearDepth(GLdouble d) { g->st.clearDepth = static_cast<float>(d); }
void APIENTRY X_glClearDepthf(GLfloat d) { g->st.clearDepth = d; }
void APIENTRY X_glClearStencil(GLint) {}
void APIENTRY X_glStencilMask(GLuint) {}
void APIENTRY X_glStencilFunc(GLenum, GLint, GLuint) { LogOnce("glStencilFunc"); }
void APIENTRY X_glStencilOp(GLenum, GLenum, GLenum) { LogOnce("glStencilOp"); }
void APIENTRY X_glPixelStorei(GLenum pname, GLint v) {
    switch (pname) {
        case GL_UNPACK_ALIGNMENT: g->st.unpackAlignment = std::max(v, 1); break;
        case GL_PACK_ALIGNMENT: g->st.packAlignment = std::max(v, 1); break;
        case GL_UNPACK_ROW_LENGTH: g->st.unpackRowLength = std::max(v, 0); break;
        default: if (v) LogOnce("glPixelStorei " + std::to_string(pname)); break;
    }
}
void APIENTRY X_glClipControl(GLenum origin, GLenum depth) {
    if (origin != GL_LOWER_LEFT || depth != GL_NEGATIVE_ONE_TO_ONE) LogOnce("glClipControl other than GL defaults");
}

// Clears, draws, compute.
void APIENTRY X_glClear(GLbitfield mask) { Clear(mask); }
void APIENTRY X_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value) { ClearBuffer(buffer, drawbuffer, value); }
void APIENTRY X_glDrawArrays(GLenum mode, GLint first, GLsizei count) { Draw(mode, first, count, 0, nullptr, 1, 0, false); }
void APIENTRY X_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n) { Draw(mode, first, count, 0, nullptr, n, 0, false); }
void APIENTRY X_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* idx) { Draw(mode, 0, count, type, idx, 1, 0, true); }
void APIENTRY X_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void* idx, GLsizei n) {
    Draw(mode, 0, count, type, idx, n, 0, true);
}
void APIENTRY X_glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* idx, GLint base) {
    Draw(mode, 0, count, type, idx, 1, base, true);
}
void APIENTRY X_glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* idx, GLsizei n, GLint base) {
    Draw(mode, 0, count, type, idx, n, base, true);
}
void APIENTRY X_glDispatchCompute(GLuint x, GLuint y, GLuint z) { Dispatch(x, y, z); }
void APIENTRY X_glDispatchComputeIndirect(GLintptr indirect) {
    Buffer* b = BoundBuffer(GL_DISPATCH_INDIRECT_BUFFER);
    if (b && b->cur.buf) Dispatch(0, 0, 0, b, indirect);
    else LogOnce("indirect dispatch without a GL_DISPATCH_INDIRECT_BUFFER skipped");
}
void APIENTRY X_glDrawArraysIndirect(GLenum mode, const void* indirect) {
    DrawArraysIndirect(mode, BoundBuffer(GL_DRAW_INDIRECT_BUFFER), reinterpret_cast<GLintptr>(indirect));
}
void APIENTRY X_glDrawElementsIndirect(GLenum mode, GLenum type, const void* indirect) {
    DrawElementsIndirect(mode, type, BoundBuffer(GL_DRAW_INDIRECT_BUFFER), reinterpret_cast<GLintptr>(indirect));
}
void APIENTRY X_glMemoryBarrier(GLbitfield) {
    if (!g->overlap && !WaitsTracked()) MarkWritten();
}

// Textures.
void APIENTRY X_glGenTextures(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextTexture++;
        g->textures[out[i]] = std::make_unique<Texture>();
    }
}
void APIENTRY X_glDeleteTextures(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i)
        if (names[i]) DestroyTexture(names[i]);
}
void APIENTRY X_glActiveTexture(GLenum unit) {
    const GLuint u = unit - GL_TEXTURE0;
    if (u < kMaxUnits) g->st.activeUnit = u;
    else LogOnce("texture unit " + std::to_string(u));
}
void APIENTRY X_glBindTexture(GLenum target, GLuint name) {
    if (name) {
        Texture* t = Tex(name);  // (by its index: bound for every map of every draw)
        if (!t) {
            auto& made = g->textures[name];
            made       = std::make_unique<Texture>();
            t          = made.get();
        }
        if (!t->target) t->target = target;
    }
    State::Unit& u = g->st.units[g->st.activeUnit];
    switch (target) {
        case GL_TEXTURE_2D: u.tex2D = name; break;
        case GL_TEXTURE_2D_ARRAY: u.tex2DArray = name; break;
        case GL_TEXTURE_3D: u.tex3D = name; break;
        case GL_TEXTURE_CUBE_MAP: u.texCube = name; break;
        case GL_TEXTURE_CUBE_MAP_ARRAY: u.texCubeArray = name; break;
        default: LogOnce("glBindTexture target " + std::to_string(target)); break;
    }
}
void APIENTRY X_glBindSampler(GLuint unit, GLuint sampler) {
    if (unit < kMaxUnits) g->st.units[unit].sampler = sampler;
    if (sampler) LogOnce("sampler objects");
}
void APIENTRY X_glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint, GLenum format, GLenum type, const void* data) {
    if (g->st.pixelUnpackBuffer) return LogOnce("pixel unpack buffer not supported for this texture upload");
    if (Texture* t = BoundTexture(target)) TexImage(*t, target, level, static_cast<GLenum>(ifmt), w, h, 1, format, type, data);
}
void APIENTRY X_glTexImage3D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLsizei d, GLint, GLenum format, GLenum type, const void* data) {
    if (g->st.pixelUnpackBuffer) return LogOnce("pixel unpack buffer not supported for this texture upload");
    if (Texture* t = BoundTexture(target)) TexImage(*t, target, level, static_cast<GLenum>(ifmt), w, h, d, format, type, data);
}
void APIENTRY X_glTexStorage2D(GLenum target, GLsizei levels, GLenum ifmt, GLsizei w, GLsizei h) {
    if (Texture* t = BoundTexture(target)) TexStorage(*t, target, levels, ifmt, w, h, 1);
}
void APIENTRY X_glTexStorage3D(GLenum target, GLsizei levels, GLenum ifmt, GLsizei w, GLsizei h, GLsizei d) {
    if (Texture* t = BoundTexture(target)) TexStorage(*t, target, levels, ifmt, w, h, d);
}
void APIENTRY X_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* data) {
    if (g->st.pixelUnpackBuffer) return LogOnce("uncompressed upload from a pixel unpack buffer not supported");
    if (Texture* t = BoundTexture(target)) TexSubImage(*t, target, level, x, y, 0, w, h, 1, format, type, data);
}
void APIENTRY X_glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                                GLenum format, GLenum type, const void* data) {
    if (g->st.pixelUnpackBuffer) return LogOnce("pixel unpack buffer not supported for this texture upload");
    if (Texture* t = BoundTexture(target)) TexSubImage(*t, target, level, x, y, z, w, h, d, format, type, data);
}
void APIENTRY X_glCompressedTexImage2D(GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h, GLint, GLsizei size,
                                       const void* data) {
    if (g->st.pixelUnpackBuffer) return LogOnce("pixel unpack buffer not supported for this texture upload");
    if (Texture* t = BoundTexture(target)) CompressedTexImage(*t, target, level, ifmt, w, h, size, data);
}
void APIENTRY X_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum,
                                          GLsizei size, const void* data) {
    Buffer* unpack = BoundBuffer(GL_PIXEL_UNPACK_BUFFER);
    if (g->st.pixelUnpackBuffer && !unpack) return;
    const BlockRegion at{static_cast<uint32_t>(level), 0, 1, x, y, static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    if (Texture* t = BoundTexture(target)) CompressedTexSubImage(*t, target, at, size, data, unpack);
}
void APIENTRY X_glCompressedTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                                          GLenum, GLsizei size, const void* data) {
    Buffer* unpack = BoundBuffer(GL_PIXEL_UNPACK_BUFFER);
    if (g->st.pixelUnpackBuffer && !unpack) return;
    const BlockRegion at{static_cast<uint32_t>(level), static_cast<uint32_t>(z), static_cast<uint32_t>(d), x, y,
                         static_cast<uint32_t>(w),     static_cast<uint32_t>(h)};
    if (Texture* t = BoundTexture(target)) CompressedTexSubImage(*t, target, at, size, data, unpack);
}
void APIENTRY X_glTexParameteri(GLenum target, GLenum pname, GLint v) { TexParam(target, pname, nullptr, &v); }
void APIENTRY X_glTexParameterf(GLenum target, GLenum pname, GLfloat v) { TexParam(target, pname, &v, nullptr); }
void APIENTRY X_glTexParameterfv(GLenum target, GLenum pname, const GLfloat* v) { TexParam(target, pname, v, nullptr); }
void APIENTRY X_glTexParameteriv(GLenum target, GLenum pname, const GLint* v) { TexParam(target, pname, nullptr, v); }
void APIENTRY X_glGenerateMipmap(GLenum target) {
    if (Texture* t = BoundTexture(target)) GenerateMips(*t);
}
void APIENTRY X_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint* v) {
    Texture* t = BoundTexture(target);
    if (!v) return;
    v[0] = 0;
    if (!t || !t->image || static_cast<uint32_t>(level) >= t->levels) return;
    switch (pname) {
        case GL_TEXTURE_WIDTH: v[0] = static_cast<GLint>(std::max(t->width >> level, 1u)); break;
        case GL_TEXTURE_HEIGHT: v[0] = static_cast<GLint>(std::max(t->height >> level, 1u)); break;
        case GL_TEXTURE_DEPTH: v[0] = static_cast<GLint>(t->target == GL_TEXTURE_3D ? std::max(t->depth >> level, 1u) : t->layers); break;
        case GL_TEXTURE_INTERNAL_FORMAT: v[0] = static_cast<GLint>(t->internalFormat); break;
        default: LogOnce("glGetTexLevelParameteriv " + std::to_string(pname)); break;
    }
}
void APIENTRY X_glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void* pixels) {
    Texture* t = BoundTexture(target);
    if (!t || !t->image || !pixels) return;
    const int    w   = static_cast<int>(std::max(t->width >> level, 1u));
    const int    h   = static_cast<int>(std::max(t->height >> level, 1u));
    const GLint  a   = g->st.packAlignment;
    const size_t row = (static_cast<size_t>(w) * ClientBytes(format, type) + a - 1) / a * a;
    uint32_t first = 0, count = 1;
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) first = target - GL_TEXTURE_CUBE_MAP_POSITIVE_X;
    else if (t->target == GL_TEXTURE_3D) count = std::max(t->depth >> level, 1u);
    else if (t->target != GL_TEXTURE_2D) count = t->layers;
    for (uint32_t i = 0; i < count; ++i)
        ReadImage(*t, static_cast<uint32_t>(level), first + i, 0, 0, w, h, format, type,
                  static_cast<uint8_t*>(pixels) + i * row * h, a);
}
void APIENTRY X_glCopyImageSubData(GLuint src, GLenum srcTarget, GLint srcLevel, GLint sx, GLint sy, GLint sz,
                                   GLuint dst, GLenum dstTarget, GLint dstLevel, GLint dx, GLint dy, GLint dz,
                                   GLsizei w, GLsizei h, GLsizei d) {
    if (srcTarget == GL_RENDERBUFFER) src = g->renderbuffers[src];
    if (dstTarget == GL_RENDERBUFFER) dst = g->renderbuffers[dst];
    Texture* s = Tex(src);
    Texture* t = Tex(dst);
    if (s && t) CopyImage(*s, srcLevel, sx, sy, sz, *t, dstLevel, dx, dy, dz, w, h, d);
}
void APIENTRY X_glBindImageTexture(GLuint unit, GLuint tex, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format) {
    if (unit >= kMaxImageUnits) return;
    g->st.images[unit] = {tex, level, layered, layer, access, format};
    UseAsStored(tex, FormatFor(format).vk);
}

// Buffers.
void APIENTRY X_glGenBuffers(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextBuffer++;
        EnsureBuffer(out[i]);
    }
}
void APIENTRY X_glDeleteBuffers(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        const GLuint b = names[i];
        if (!b) continue;
        State& s = g->st;
        for (GLuint* p : {&s.arrayBuffer, &s.genericUbo, &s.genericSsbo, &s.pixelUnpackBuffer})
            if (*p == b) *p = 0;
        for (auto& ix : s.ubo) if (ix.buf == b) ix = {};
        for (auto& ix : s.ssbo) if (ix.buf == b) ix = {};
        if (VertexArray* va = Vao(s.vao))
            if (va->elementBuffer == b) va->elementBuffer = 0;
        DestroyBuffer(b);
    }
}
void APIENTRY X_glBindBuffer(GLenum target, GLuint name) {
    if (name) EnsureBuffer(name);
    if (GLuint* p = BufferBinding(target)) *p = name;
}
void APIENTRY X_glBindBufferBase(GLenum target, GLuint index, GLuint name) {
    if (name && !Buf(name)) EnsureBuffer(name);
    if (index >= kMaxBufferSlots) return;
    if (target == GL_UNIFORM_BUFFER) { g->st.ubo[index] = {name, 0, 0}; g->st.genericUbo = name; }
    else if (target == GL_SHADER_STORAGE_BUFFER) { g->st.ssbo[index] = {name, 0, 0}; g->st.genericSsbo = name; }
    else LogOnce("glBindBufferBase target " + std::to_string(target));
}
void APIENTRY X_glBindBufferRange(GLenum target, GLuint index, GLuint name, GLintptr offset, GLsizeiptr size) {
    if (name && !Buf(name)) EnsureBuffer(name);
    if (index >= kMaxBufferSlots) return;
    if (target == GL_UNIFORM_BUFFER) { g->st.ubo[index] = {name, offset, size}; g->st.genericUbo = name; }
    else if (target == GL_SHADER_STORAGE_BUFFER) { g->st.ssbo[index] = {name, offset, size}; g->st.genericSsbo = name; }
}
void APIENTRY X_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    if (Buffer* b = BoundBuffer(target)) BufferData(*b, size, data, usage);
}
void APIENTRY X_glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void* data) {
    if (Buffer* b = BoundBuffer(target)) ReadBuffer(*b, offset, size, data);
}
void APIENTRY X_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    if (Buffer* b = BoundBuffer(target)) BufferSubData(*b, offset, size, data);
}

// Vertex arrays.
void APIENTRY X_glGenVertexArrays(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextVao++;
        g->vaos[out[i]] = std::make_unique<VertexArray>();
    }
}
void APIENTRY X_glDeleteVertexArrays(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        if (!names[i]) continue;
        if (g->st.vao == names[i]) g->st.vao = 0;
        g->vaos.erase(names[i]);
    }
}
void APIENTRY X_glBindVertexArray(GLuint name) {
    auto& va = g->vaos[name];
    if (!va) va = std::make_unique<VertexArray>();
    g->st.vao = name;
}
VertexAttrib* Attrib(GLuint index) {
    VertexArray* va = Vao(g->st.vao);
    if (!va || index >= kMaxAttribs) return nullptr;
    ++va->version;  // (reads too: rare)
    return &va->attribs[index];
}
void APIENTRY X_glEnableVertexAttribArray(GLuint i) { if (VertexAttrib* a = Attrib(i)) a->enabled = true; }
void APIENTRY X_glDisableVertexAttribArray(GLuint i) { if (VertexAttrib* a = Attrib(i)) a->enabled = false; }
void SetAttrib(GLuint i, GLint size, GLenum type, bool normalized, bool integer, GLsizei stride, const void* ptr) {
    VertexAttrib* a = Attrib(i);
    if (!a) return;
    if (!g->st.arrayBuffer) LogOnce("client-side vertex arrays");
    a->size       = size;
    a->type       = type;
    a->normalized = normalized;
    a->integer    = integer;
    a->stride     = stride;
    a->offset     = reinterpret_cast<uintptr_t>(ptr);
    a->buffer     = g->st.arrayBuffer;
}
void APIENTRY X_glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr) {
    SetAttrib(i, size, type, norm, false, stride, ptr);
}
void APIENTRY X_glVertexAttribIPointer(GLuint i, GLint size, GLenum type, GLsizei stride, const void* ptr) {
    SetAttrib(i, size, type, false, true, stride, ptr);
}
void APIENTRY X_glVertexAttribDivisor(GLuint i, GLuint divisor) { if (VertexAttrib* a = Attrib(i)) a->divisor = divisor; }
void APIENTRY X_glGetVertexAttribiv(GLuint i, GLenum pname, GLint* v) {
    VertexAttrib* a = Attrib(i);
    if (!a || !v) return;
    switch (pname) {
        case GL_VERTEX_ATTRIB_ARRAY_ENABLED: v[0] = a->enabled; break;
        case GL_VERTEX_ATTRIB_ARRAY_SIZE: v[0] = a->size; break;
        case GL_VERTEX_ATTRIB_ARRAY_STRIDE: v[0] = a->stride; break;
        case GL_VERTEX_ATTRIB_ARRAY_TYPE: v[0] = static_cast<GLint>(a->type); break;
        case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: v[0] = a->normalized; break;
        case GL_VERTEX_ATTRIB_ARRAY_INTEGER: v[0] = a->integer; break;
        case GL_VERTEX_ATTRIB_ARRAY_DIVISOR: v[0] = static_cast<GLint>(a->divisor); break;
        case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: v[0] = static_cast<GLint>(a->buffer); break;
        default: v[0] = 0; break;
    }
}
void APIENTRY X_glGetVertexAttribPointerv(GLuint i, GLenum, void** p) {
    VertexAttrib* a = Attrib(i);
    if (p) *p = a ? reinterpret_cast<void*>(a->offset) : nullptr;
}

// Framebuffers and renderbuffers.
void APIENTRY X_glGenFramebuffers(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextFb++;
        g->framebuffers[out[i]] = std::make_unique<Framebuffer>();
    }
}
void APIENTRY X_glDeleteFramebuffers(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        const GLuint f = names[i];
        if (!f) continue;
        if (g->scope.active && g->scope.fb == f) EndScope();
        if (g->st.drawFb == f) g->st.drawFb = 0;
        if (g->st.readFb == f) g->st.readFb = 0;
        g->framebuffers.erase(f);
    }
}
void APIENTRY X_glBindFramebuffer(GLenum target, GLuint name) {
    if (name) {
        auto& fb = g->framebuffers[name];
        if (!fb) fb = std::make_unique<Framebuffer>();
    }
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) g->st.drawFb = name;
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) g->st.readFb = name;
}
GLenum APIENTRY X_glCheckFramebufferStatus(GLenum target) {
    Framebuffer* fb = TargetFb(target);
    if (!fb) return GL_FRAMEBUFFER_UNDEFINED;
    if (fb == &g->defaultFb) return GL_FRAMEBUFFER_COMPLETE;
    bool any = fb->depth.tex && Tex(fb->depth.tex);
    for (const Attachment& a : fb->color) any = any || (a.tex && Tex(a.tex));
    return any ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}
void APIENTRY X_glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum texTarget, GLuint tex, GLint level) {
    if (Attachment* a = AttachPoint(target, attachment)) {
        const bool face = texTarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && texTarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
        *a = {tex, level, face ? static_cast<int>(texTarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0, false};
        UseAsTarget(tex);
    }
}
void APIENTRY X_glFramebufferTexture(GLenum target, GLenum attachment, GLuint tex, GLint level) {
    if (Attachment* a = AttachPoint(target, attachment)) {
        Texture* t = tex ? Tex(tex) : nullptr;
        *a = {tex, level, 0, t && t->target != GL_TEXTURE_2D};
        UseAsTarget(tex);
    }
}
void APIENTRY X_glFramebufferTextureLayer(GLenum target, GLenum attachment, GLuint tex, GLint level, GLint layer) {
    if (Attachment* a = AttachPoint(target, attachment)) *a = {tex, level, layer, false};
    UseAsTarget(tex);
}
void APIENTRY X_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum, GLuint rb) {
    if (Attachment* a = AttachPoint(target, attachment)) *a = {rb ? g->renderbuffers[rb] : 0, 0, 0, false};
    if (rb) UseAsTarget(g->renderbuffers[rb]);
}
void APIENTRY X_glDrawBuffers(GLsizei n, const GLenum* bufs) {
    Framebuffer* fb = Fb(g->st.drawFb);
    if (!fb) return;
    fb->numDrawBuffers = std::clamp<int>(n, 0, kMaxDrawBuffers);
    for (int i = 0; i < fb->numDrawBuffers; ++i) fb->drawBuffers[i] = bufs[i];
    fb->generation++;
}
void APIENTRY X_glDrawBuffer(GLenum buf) {
    Framebuffer* fb = Fb(g->st.drawFb);
    if (!fb) return;
    fb->numDrawBuffers = buf == GL_NONE ? 0 : 1;
    fb->drawBuffers[0] = buf;
    fb->generation++;
}
void APIENTRY X_glReadBuffer(GLenum buf) {
    if (Framebuffer* fb = Fb(g->st.readFb)) fb->readBuffer = buf;
}
void APIENTRY X_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter) {
    if (mask & ~static_cast<GLbitfield>(GL_COLOR_BUFFER_BIT)) LogOnce("glBlitFramebuffer of depth or stencil skipped");
    if (mask & GL_COLOR_BUFFER_BIT) BlitFramebuffer({sx0, sy0, sx1, sy1}, {dx0, dy0, dx1, dy1}, filter == GL_LINEAR);
}
void APIENTRY X_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* dst) {
    ReadPixels(x, y, w, h, format, type, dst);
}
void APIENTRY X_glGenRenderbuffers(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextRb++;
        GLuint tex = 0;
        NewInternalTexture(&tex);
        g->renderbuffers[out[i]] = tex;
    }
}
void APIENTRY X_glDeleteRenderbuffers(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->renderbuffers.find(names[i]);
        if (it == g->renderbuffers.end()) continue;
        DestroyTexture(it->second);
        if (g->st.renderbuffer == names[i]) g->st.renderbuffer = 0;
        g->renderbuffers.erase(it);
    }
}
void APIENTRY X_glBindRenderbuffer(GLenum, GLuint rb) {
    if (rb && !g->renderbuffers.count(rb)) {
        GLuint tex = 0;
        NewInternalTexture(&tex);
        g->renderbuffers[rb] = tex;
    }
    g->st.renderbuffer = rb;
}
void APIENTRY X_glRenderbufferStorage(GLenum, GLenum ifmt, GLsizei w, GLsizei h) {
    auto it = g->renderbuffers.find(g->st.renderbuffer);
    if (it == g->renderbuffers.end()) return;
    if (Texture* t = Tex(it->second)) TexStorage(*t, GL_TEXTURE_2D, 1, ifmt, w, h, 1);
}

// Shaders and programs. Shaders and programs share one name space, as in GL.
GLuint APIENTRY X_glCreateShader(GLenum type) {
    const GLuint n = g->nextProgram++;
    auto& s        = g->shaderObjs[n];
    s              = std::make_unique<ShaderObj>();
    s->type        = type;
    return n;
}
void APIENTRY X_glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    auto it = g->shaderObjs.find(shader);
    if (it == g->shaderObjs.end()) return;
    std::string& src = it->second->source;
    src.clear();
    for (GLsizei i = 0; i < count; ++i) {
        if (!strings[i]) continue;
        if (lengths && lengths[i] >= 0) src.append(strings[i], static_cast<size_t>(lengths[i]));
        else src.append(strings[i]);
    }
}
void APIENTRY X_glCompileShader(GLuint shader) {
    auto it = g->shaderObjs.find(shader);
    if (it != g->shaderObjs.end()) CompileShader(*it->second);
}
void APIENTRY X_glGetShaderiv(GLuint shader, GLenum pname, GLint* v) {
    auto it = g->shaderObjs.find(shader);
    if (!v) return;
    v[0] = 0;
    if (it == g->shaderObjs.end()) return;
    const ShaderObj& s = *it->second;
    switch (pname) {
        case GL_COMPILE_STATUS: v[0] = s.compiled; break;
        case GL_INFO_LOG_LENGTH: v[0] = s.log.empty() ? 0 : static_cast<GLint>(s.log.size() + 1); break;
        case GL_SHADER_TYPE: v[0] = static_cast<GLint>(s.type); break;
        case GL_SHADER_SOURCE_LENGTH: v[0] = static_cast<GLint>(s.source.size() + 1); break;
        case GL_DELETE_STATUS: v[0] = g_deletedShaders.count(shader) ? 1 : 0; break;
        default: break;
    }
}
void CopyLog(const std::string& log, GLsizei max, GLsizei* len, GLchar* out) {
    if (!out || max <= 0) {
        if (len) *len = 0;
        return;
    }
    const GLsizei n = std::min<GLsizei>(static_cast<GLsizei>(log.size()), max - 1);
    std::memcpy(out, log.data(), static_cast<size_t>(n));
    out[n] = 0;
    if (len) *len = n;
}
void APIENTRY X_glGetShaderInfoLog(GLuint shader, GLsizei max, GLsizei* len, GLchar* out) {
    auto it = g->shaderObjs.find(shader);
    CopyLog(it == g->shaderObjs.end() ? std::string() : it->second->log, max, len, out);
}
bool ShaderAttached(GLuint shader) {
    for (const auto& [n, p] : g->programs)
        if (std::find(p->shaders.begin(), p->shaders.end(), shader) != p->shaders.end()) return true;
    return false;
}
void APIENTRY X_glDeleteShader(GLuint shader) {
    if (!shader) return;
    if (ShaderAttached(shader)) g_deletedShaders.insert(shader);
    else g->shaderObjs.erase(shader);
}
GLuint APIENTRY X_glCreateProgram() {
    const GLuint n = g->nextProgram++;
    g->programs[n] = std::make_unique<Program>();
    return n;
}
void APIENTRY X_glAttachShader(GLuint program, GLuint shader) {
    auto it = g->programs.find(program);
    if (it != g->programs.end()) it->second->shaders.push_back(shader);
}
void APIENTRY X_glDetachShader(GLuint program, GLuint shader) {
    auto it = g->programs.find(program);
    if (it == g->programs.end()) return;
    auto& v = it->second->shaders;
    v.erase(std::remove(v.begin(), v.end(), shader), v.end());
    if (g_deletedShaders.count(shader) && !ShaderAttached(shader)) {
        g_deletedShaders.erase(shader);
        g->shaderObjs.erase(shader);
    }
}
void APIENTRY X_glLinkProgram(GLuint program) {
    auto it = g->programs.find(program);
    if (it == g->programs.end()) return;
    LinkProgram(*it->second);
    g->boundGraphics = nullptr;  // the same Program may now hold other shader objects
    g->boundCompute  = nullptr;
}
void APIENTRY X_glDeleteProgram(GLuint program) {
    auto it = g->programs.find(program);
    if (it == g->programs.end()) return;
    MeasureProgram(program, *it->second);
    DestroyProgram(*it->second);
    std::vector<GLuint> shaders = it->second->shaders;
    if (g->st.program == program) g->st.program = 0;
    g_curName = 0, g_curProgram = nullptr;
    if (g->boundGraphics == it->second.get()) g->boundGraphics = nullptr;
    if (g->boundCompute == it->second.get()) g->boundCompute = nullptr;
    g->programs.erase(it);
    for (GLuint s : shaders)
        if (g_deletedShaders.count(s) && !ShaderAttached(s)) {
            g_deletedShaders.erase(s);
            g->shaderObjs.erase(s);
        }
}
GLboolean APIENTRY X_glIsProgram(GLuint program) { return g->programs.count(program) ? GL_TRUE : GL_FALSE; }
void APIENTRY X_glUseProgram(GLuint program) { g->st.program = program; }
void APIENTRY X_glGetProgramiv(GLuint program, GLenum pname, GLint* v) {
    auto it = g->programs.find(program);
    if (!v) return;
    v[0] = 0;
    if (it == g->programs.end()) return;
    const Program& p = *it->second;
    switch (pname) {
        case GL_LINK_STATUS: v[0] = p.linked; break;
        case GL_VALIDATE_STATUS: v[0] = p.linked; break;
        case GL_INFO_LOG_LENGTH: v[0] = p.log.empty() ? 0 : static_cast<GLint>(p.log.size() + 1); break;
        case GL_ATTACHED_SHADERS: v[0] = static_cast<GLint>(p.shaders.size()); break;
        case GL_ACTIVE_UNIFORMS: v[0] = static_cast<GLint>(p.leaves.size()); break;
        case GL_ACTIVE_ATTRIBUTES: v[0] = static_cast<GLint>(p.inputs.size()); break;
        case GL_DELETE_STATUS: v[0] = 0; break;
        default: LogOnce("glGetProgramiv " + std::to_string(pname)); break;
    }
}
void APIENTRY X_glGetProgramInfoLog(GLuint program, GLsizei max, GLsizei* len, GLchar* out) {
    auto it = g->programs.find(program);
    CopyLog(it == g->programs.end() ? std::string() : it->second->log, max, len, out);
}
void APIENTRY X_glValidateProgram(GLuint) {}
GLint APIENTRY X_glGetUniformLocation(GLuint program, const GLchar* name) {
    auto it = g->programs.find(program);
    return it == g->programs.end() || !name ? -1 : UniformLocation(*it->second, name);
}
GLint APIENTRY X_glGetAttribLocation(GLuint program, const GLchar* name) {
    auto it = g->programs.find(program);
    if (it == g->programs.end() || !name) return -1;
    auto a = it->second->attribLocations.find(name);
    return a == it->second->attribLocations.end() ? -1 : a->second;
}
void Uf(GLint loc, int comps, int count, const GLfloat* f) {
    if (Program* p = CurProgram()) SetUniform(*p, loc, comps, count, f, nullptr, false);
}
void Ui(GLint loc, int comps, int count, const GLint* i) {
    if (Program* p = CurProgram()) SetUniform(*p, loc, comps, count, nullptr, i, false);
}
void APIENTRY X_glUniform1i(GLint l, GLint a) { Ui(l, 1, 1, &a); }
void APIENTRY X_glUniform2i(GLint l, GLint a, GLint b) { const GLint v[2] = {a, b}; Ui(l, 2, 1, v); }
void APIENTRY X_glUniform3i(GLint l, GLint a, GLint b, GLint c) { const GLint v[3] = {a, b, c}; Ui(l, 3, 1, v); }
void APIENTRY X_glUniform4i(GLint l, GLint a, GLint b, GLint c, GLint d) { const GLint v[4] = {a, b, c, d}; Ui(l, 4, 1, v); }
void APIENTRY X_glUniform1iv(GLint l, GLsizei n, const GLint* v) { Ui(l, 1, n, v); }
void APIENTRY X_glUniform2iv(GLint l, GLsizei n, const GLint* v) { Ui(l, 2, n, v); }
void APIENTRY X_glUniform3iv(GLint l, GLsizei n, const GLint* v) { Ui(l, 3, n, v); }
void APIENTRY X_glUniform4iv(GLint l, GLsizei n, const GLint* v) { Ui(l, 4, n, v); }
void APIENTRY X_glUniform1ui(GLint l, GLuint a) { const GLint v = static_cast<GLint>(a); Ui(l, 1, 1, &v); }
void APIENTRY X_glUniform1f(GLint l, GLfloat a) { Uf(l, 1, 1, &a); }
void APIENTRY X_glUniform2f(GLint l, GLfloat a, GLfloat b) { const GLfloat v[2] = {a, b}; Uf(l, 2, 1, v); }
void APIENTRY X_glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { const GLfloat v[3] = {a, b, c}; Uf(l, 3, 1, v); }
void APIENTRY X_glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { const GLfloat v[4] = {a, b, c, d}; Uf(l, 4, 1, v); }
void APIENTRY X_glUniform1fv(GLint l, GLsizei n, const GLfloat* v) { Uf(l, 1, n, v); }
void APIENTRY X_glUniform2fv(GLint l, GLsizei n, const GLfloat* v) { Uf(l, 2, n, v); }
void APIENTRY X_glUniform3fv(GLint l, GLsizei n, const GLfloat* v) { Uf(l, 3, n, v); }
void APIENTRY X_glUniform4fv(GLint l, GLsizei n, const GLfloat* v) { Uf(l, 4, n, v); }
void APIENTRY X_glUniformMatrix3fv(GLint l, GLsizei n, GLboolean transpose, const GLfloat* v) {
    if (transpose) LogOnce("transposed matrix uniform");
    if (Program* p = CurProgram()) SetUniform(*p, l, 9, n, v, nullptr, true);
}
void APIENTRY X_glUniformMatrix4fv(GLint l, GLsizei n, GLboolean transpose, const GLfloat* v) {
    if (transpose) LogOnce("transposed matrix uniform");
    if (Program* p = CurProgram()) SetUniform(*p, l, 16, n, v, nullptr, true);
}

// Queries.
void APIENTRY X_glGenQueries(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = g->nextQuery++;
        g->queries[out[i]] = std::make_unique<Query>();
    }
}
void APIENTRY X_glDeleteQueries(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        if (g->st.activeOcclusion == names[i]) {
            auto it = g->queries.find(names[i]);
            if (it != g->queries.end()) QueryEnd(*it->second);
            g->st.activeOcclusion = 0;
        }
        g->queries.erase(names[i]);
    }
}
Query* QueryObj(GLuint id) {
    auto& q = g->queries[id];
    if (!q) q = std::make_unique<Query>();
    q->name = id;
    return q.get();
}
void APIENTRY X_glBeginQuery(GLenum target, GLuint id) {
    if (target != GL_SAMPLES_PASSED && target != GL_ANY_SAMPLES_PASSED && target != GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
        LogOnce("glBeginQuery target " + std::to_string(target));
        return;
    }
    if (g->st.activeOcclusion) return;
    Query* q              = QueryObj(id);
    q->target             = target;
    g->st.activeOcclusion = id;
    QueryBegin(*q);
}
void APIENTRY X_glEndQuery(GLenum) {
    const GLuint id = g->st.activeOcclusion;
    if (!id) return;
    Query& q = *QueryObj(id);
    QueryEnd(q);
    ++q.uses;
    if (q.ready) PublishQuery(q);
    g->st.activeOcclusion = 0;
}
void APIENTRY X_glQueryCounter(GLuint id, GLenum) {
    Query& q = *QueryObj(id);
    QueryTimestamp(q);
    ++q.uses;
    if (q.ready) PublishQuery(q);
}
template <typename T>
void QueryGet(GLuint id, GLenum pname, T* v) {
    if (!v) return;
    auto it = g->queries.find(id);
    if (it == g->queries.end()) {
        *v = 0;
        return;
    }
    Query& q = *it->second;
    if (pname == GL_QUERY_RESULT_AVAILABLE) *v = QueryResult(q, false) ? 1 : 0;
    else if (pname == GL_QUERY_RESULT_NO_WAIT) { if (QueryResult(q, false)) *v = static_cast<T>(q.result); }
    else *v = QueryResult(q, true) ? static_cast<T>(q.result) : 0;
}
void APIENTRY X_glGetQueryObjectiv(GLuint id, GLenum pname, GLint* v) { QueryGet(id, pname, v); }
void APIENTRY X_glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint* v) { QueryGet(id, pname, v); }
void APIENTRY X_glGetQueryObjecti64v(GLuint id, GLenum pname, GLint64* v) { QueryGet(id, pname, v); }
void APIENTRY X_glGetQueryObjectui64v(GLuint id, GLenum pname, GLuint64* v) { QueryGet(id, pname, v); }

// --- name table and traps ------------------------------------------------------------------------

// SE_VK_PROFILE=1: glad gets a timed wrapper of each entry point instead; the time spent in each
// GL function, by name, is printed at exit ("## vk call ..."), with Present's (slot 0).
struct CallStat {
    const char* name  = nullptr;
    uint64_t    calls = 0;
    double      ms    = 0.0;
};
std::vector<CallStat> g_callStats{CallStat{"(present)"}};

struct CallTimer {
    size_t                                slot;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~CallTimer() {
        CallStat& s = g_callStats[slot];
        ++s.calls;
        s.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
};

template <auto F>
struct Timed;
template <class R, class... A, R(APIENTRY* F)(A...)>
struct Timed<F> {
    static inline size_t slot = 0;  // 0: not handed out yet
    static R APIENTRY    Call(A... a) {
        CallTimer timer{slot};
        return F(a...);
    }
};

#include "VkGlQueued.inl"

struct FnEntry {
    const char* name;
    void*       plain;
    void*       timed;
    void*       synced;  // with the queue on, unless kQueued has it
    size_t*     slot;
};
#define SE_VKGL_FN(n) FnEntry{#n, reinterpret_cast<void*>(&X_##n), reinterpret_cast<void*>(&Timed<&X_##n>::Call), reinterpret_cast<void*>(&Synced<&X_##n>::Call), &Timed<&X_##n>::slot}
const FnEntry kFunctions[] = {
    SE_VKGL_FN(glGetString), SE_VKGL_FN(glGetStringi), SE_VKGL_FN(glGetError), SE_VKGL_FN(glDebugMessageCallback),
    SE_VKGL_FN(glDebugMessageControl), SE_VKGL_FN(glObjectLabel), SE_VKGL_FN(glPushDebugGroup), SE_VKGL_FN(glPopDebugGroup),
    SE_VKGL_FN(glFinish), SE_VKGL_FN(glFlush), SE_VKGL_FN(glHint),
    SE_VKGL_FN(glGetIntegerv), SE_VKGL_FN(glGetFloatv), SE_VKGL_FN(glGetBooleanv), SE_VKGL_FN(glIsEnabled),
    SE_VKGL_FN(glEnable), SE_VKGL_FN(glDisable),
    SE_VKGL_FN(glViewport), SE_VKGL_FN(glScissor), SE_VKGL_FN(glBlendFunc), SE_VKGL_FN(glBlendFuncSeparate),
    SE_VKGL_FN(glBlendEquation), SE_VKGL_FN(glBlendEquationSeparate), SE_VKGL_FN(glColorMask), SE_VKGL_FN(glDepthFunc),
    SE_VKGL_FN(glDepthMask), SE_VKGL_FN(glCullFace), SE_VKGL_FN(glFrontFace), SE_VKGL_FN(glPolygonMode),
    SE_VKGL_FN(glPolygonOffset), SE_VKGL_FN(glLineWidth), SE_VKGL_FN(glClearColor), SE_VKGL_FN(glClearDepth),
    SE_VKGL_FN(glClearDepthf), SE_VKGL_FN(glClearStencil), SE_VKGL_FN(glStencilMask), SE_VKGL_FN(glStencilFunc),
    SE_VKGL_FN(glStencilOp), SE_VKGL_FN(glPixelStorei), SE_VKGL_FN(glClipControl),
    SE_VKGL_FN(glClear), SE_VKGL_FN(glClearBufferfv), SE_VKGL_FN(glDrawArrays), SE_VKGL_FN(glDrawArraysInstanced),
    SE_VKGL_FN(glDrawElements), SE_VKGL_FN(glDrawElementsInstanced), SE_VKGL_FN(glDrawElementsBaseVertex),
    SE_VKGL_FN(glDrawElementsInstancedBaseVertex), SE_VKGL_FN(glDispatchCompute), SE_VKGL_FN(glDispatchComputeIndirect), SE_VKGL_FN(glMemoryBarrier), SE_VKGL_FN(glDrawArraysIndirect), SE_VKGL_FN(glDrawElementsIndirect),
    SE_VKGL_FN(glGenTextures), SE_VKGL_FN(glDeleteTextures), SE_VKGL_FN(glActiveTexture), SE_VKGL_FN(glBindTexture),
    SE_VKGL_FN(glBindSampler), SE_VKGL_FN(glTexImage2D), SE_VKGL_FN(glTexImage3D), SE_VKGL_FN(glTexStorage2D),
    SE_VKGL_FN(glTexStorage3D), SE_VKGL_FN(glTexSubImage2D), SE_VKGL_FN(glTexSubImage3D),
    SE_VKGL_FN(glCompressedTexImage2D), SE_VKGL_FN(glCompressedTexSubImage2D), SE_VKGL_FN(glCompressedTexSubImage3D),
    SE_VKGL_FN(glTexParameteri),
    SE_VKGL_FN(glTexParameterf), SE_VKGL_FN(glTexParameterfv), SE_VKGL_FN(glTexParameteriv), SE_VKGL_FN(glGenerateMipmap),
    SE_VKGL_FN(glGetTexLevelParameteriv), SE_VKGL_FN(glGetTexImage), SE_VKGL_FN(glCopyImageSubData),
    SE_VKGL_FN(glBindImageTexture),
    SE_VKGL_FN(glGenBuffers), SE_VKGL_FN(glDeleteBuffers), SE_VKGL_FN(glBindBuffer), SE_VKGL_FN(glBindBufferBase),
    SE_VKGL_FN(glBindBufferRange), SE_VKGL_FN(glBufferData), SE_VKGL_FN(glBufferSubData), SE_VKGL_FN(glGetBufferSubData),
    SE_VKGL_FN(glGenVertexArrays), SE_VKGL_FN(glDeleteVertexArrays), SE_VKGL_FN(glBindVertexArray),
    SE_VKGL_FN(glEnableVertexAttribArray), SE_VKGL_FN(glDisableVertexAttribArray), SE_VKGL_FN(glVertexAttribPointer),
    SE_VKGL_FN(glVertexAttribIPointer), SE_VKGL_FN(glVertexAttribDivisor), SE_VKGL_FN(glGetVertexAttribiv),
    SE_VKGL_FN(glGetVertexAttribPointerv),
    SE_VKGL_FN(glGenFramebuffers), SE_VKGL_FN(glDeleteFramebuffers), SE_VKGL_FN(glBindFramebuffer),
    SE_VKGL_FN(glCheckFramebufferStatus), SE_VKGL_FN(glFramebufferTexture2D), SE_VKGL_FN(glFramebufferTexture),
    SE_VKGL_FN(glFramebufferTextureLayer), SE_VKGL_FN(glFramebufferRenderbuffer), SE_VKGL_FN(glDrawBuffers),
    SE_VKGL_FN(glDrawBuffer), SE_VKGL_FN(glReadBuffer), SE_VKGL_FN(glReadPixels), SE_VKGL_FN(glBlitFramebuffer), SE_VKGL_FN(glGenRenderbuffers),
    SE_VKGL_FN(glDeleteRenderbuffers), SE_VKGL_FN(glBindRenderbuffer), SE_VKGL_FN(glRenderbufferStorage),
    SE_VKGL_FN(glCreateShader), SE_VKGL_FN(glShaderSource), SE_VKGL_FN(glCompileShader), SE_VKGL_FN(glGetShaderiv),
    SE_VKGL_FN(glGetShaderInfoLog), SE_VKGL_FN(glDeleteShader), SE_VKGL_FN(glCreateProgram), SE_VKGL_FN(glAttachShader),
    SE_VKGL_FN(glDetachShader), SE_VKGL_FN(glLinkProgram), SE_VKGL_FN(glDeleteProgram), SE_VKGL_FN(glIsProgram),
    SE_VKGL_FN(glUseProgram), SE_VKGL_FN(glGetProgramiv), SE_VKGL_FN(glGetProgramInfoLog), SE_VKGL_FN(glValidateProgram),
    SE_VKGL_FN(glGetUniformLocation), SE_VKGL_FN(glGetAttribLocation),
    SE_VKGL_FN(glUniform1i), SE_VKGL_FN(glUniform2i), SE_VKGL_FN(glUniform3i), SE_VKGL_FN(glUniform4i),
    SE_VKGL_FN(glUniform1iv), SE_VKGL_FN(glUniform2iv), SE_VKGL_FN(glUniform3iv), SE_VKGL_FN(glUniform4iv),
    SE_VKGL_FN(glUniform1ui), SE_VKGL_FN(glUniform1f), SE_VKGL_FN(glUniform2f), SE_VKGL_FN(glUniform3f),
    SE_VKGL_FN(glUniform4f), SE_VKGL_FN(glUniform1fv), SE_VKGL_FN(glUniform2fv), SE_VKGL_FN(glUniform3fv),
    SE_VKGL_FN(glUniform4fv), SE_VKGL_FN(glUniformMatrix3fv), SE_VKGL_FN(glUniformMatrix4fv),
    SE_VKGL_FN(glGenQueries), SE_VKGL_FN(glDeleteQueries), SE_VKGL_FN(glBeginQuery), SE_VKGL_FN(glEndQuery),
    SE_VKGL_FN(glQueryCounter), SE_VKGL_FN(glGetQueryObjectiv), SE_VKGL_FN(glGetQueryObjectuiv),
    SE_VKGL_FN(glGetQueryObjecti64v), SE_VKGL_FN(glGetQueryObjectui64v),
};
#undef SE_VKGL_FN

// A GL function without an implementation: called with whatever arguments, it only reports its
// name once (Windows x64 has one calling convention, so the caller cleans up either way).
constexpr int kTraps = 1024;
const char*   g_trapNames[kTraps];
int           g_trapCount = 0;

void TrapHit(int i) { LogOnce(std::string("GL function without a Vulkan version: ") + (g_trapNames[i] ? g_trapNames[i] : "?")); }

template <int I>
uintptr_t APIENTRY Trap() {
    TrapHit(I);
    return 0;
}

template <int... I>
std::array<void*, sizeof...(I)> MakeTraps(std::integer_sequence<int, I...>) {
    return {reinterpret_cast<void*>(&Trap<I>)...};
}

}  // namespace

void* GetProc(const char* name) {
    static const std::unordered_map<std::string, const FnEntry*> table = [] {
        std::unordered_map<std::string, const FnEntry*> t;
        for (const FnEntry& e : kFunctions) t[e.name] = &e;
        return t;
    }();
    static const bool profile = [] {
        const char* p = std::getenv("SE_VK_PROFILE");
        return p && p[0] == '1';
    }();
    static const std::array<void*, kTraps>              traps = MakeTraps(std::make_integer_sequence<int, kTraps>{});
    if (g_version.empty()) {
        g_version  = "4.6.0 vkgl (Vulkan " + std::to_string(VK_API_VERSION_MAJOR(g->props.apiVersion)) + "." +
                    std::to_string(VK_API_VERSION_MINOR(g->props.apiVersion)) + ")";
        g_renderer = std::string(g->props.deviceName) + " (Vulkan)";
    }
    auto it = table.find(name);
    if (it != table.end()) {
        const FnEntry& e = *it->second;
        if (*e.slot == 0) {
            *e.slot = g_callStats.size();
            g_callStats.push_back({e.name});
        }
        if (g_queue.On()) {
            g_profileCalls        = profile;
            g_syncs[e.slot].first = e.name;
            for (const QueuedEntry& q : kQueued)
                if (it->first == q.name) return q.call;
            return e.synced;
        }
        if (!profile) return e.plain;
        return e.timed;
    }
    for (int i = 0; i < g_trapCount; ++i)
        if (std::strcmp(g_trapNames[i], name) == 0) return traps[i];
    if (g_trapCount >= kTraps) return nullptr;
    g_trapNames[g_trapCount] = name;  // glad passes string literals
    return traps[g_trapCount++];
}

void PublishQuery(const Query& q) {
    if (!g_queue.On()) return;
    std::lock_guard lock(g_answersLock);
    g_answers[q.name] = {q.uses, q.result};
}

void StartQueue() {
    const char* v = std::getenv("SE_VK_THREAD");
    if (v && v[0] == '0') return;
    g_made = g->st;
    g_queue.Start();
}

namespace {
void SetOverlap(bool on) {
    static const bool allowed = [] { const char* v = std::getenv("SE_VK_OVERLAP"); return !(v && v[0] == '0'); }();
    g->overlap = on && allowed;
    g_waits.Overlap(g->overlap);
    if (!g->overlap && g->overlapWritten) MarkWritten();
}
void AskOverlap(bool on) {
    if (!g) return;
    if (g_queue.On()) *static_cast<bool*>(g_queue.Push([](void* p) { SetOverlap(*static_cast<bool*>(p)); }, sizeof(bool))) = on;
    else SetOverlap(on);
}
}  // namespace
void BeginOverlap() { AskOverlap(true); }
void EndOverlap() { AskOverlap(false); }

// (The queue keeps plain bytes only: the shared pointer goes by its address, and whoever runs this frees it.)
struct LateRead {
    GLuint                    buffer;
    std::shared_ptr<Arrival>* out;
};
static void RunReadLater(LateRead read) {
    const std::unique_ptr<std::shared_ptr<Arrival>> owned(read.out);
    if (Buffer* b = Buf(read.buffer)) ReadBufferLater(*b, *owned);
}
void ReadLater(unsigned buffer, const std::shared_ptr<Arrival>& out) {
    if (g) RunQueued<&RunReadLater>(LateRead{buffer, new std::shared_ptr<Arrival>(out)});
}

void PassesBegin(uint32_t frame) {
    if (g) RunQueued<&TallyBegin>(frame);
}
void PassEnd(const char* name) {
    if (g) RunQueued<&TallyEnd>(name);
}
void PauseOverdraw(bool paused) {
    if (g && OverdrawOn()) RunQueued<&OverdrawPauseNow>(paused);
}
void OverdrawMark(const char* name) {
    if (g && OverdrawOn()) RunQueued<&OverdrawMarkNow>(name);
}
void LogMemory(bool last) {
    if (g) RunQueued<&TallyMemory>(last);
    if (last) DrainQueue();
}

void DrainQueue() {
    if (g_queue.On()) g_queue.Drain();
}

bool QueuePresent(int w, int h) {
    if (!g_queue.On()) return false;
    struct Size {
        int      w, h;
        uint32_t logged;
    };
    *static_cast<Size*>(g_queue.Push(
        [](void* p) {
            const Size s = *static_cast<Size*>(p);
            PresentFrame(s.w, s.h, true, s.logged);
            g_presentsDone.fetch_add(1);
            g_presentsDone.notify_one();
        },
        sizeof(Size))) = {w, h, perf::FrameLog::Get().Frame()};
    g_queue.Kick();
    ++g_presentsAsked;
    // One frame ahead of the worker at most: what is seen is no older than it has to be.
    const auto t0 = std::chrono::steady_clock::now();
    for (uint64_t done = g_presentsDone.load(); g_presentsAsked - done > 1; done = g_presentsDone.load()) g_presentsDone.wait(done);
    const auto t1 = std::chrono::steady_clock::now();
    g_frameWaitMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
    perf::FrameLog::Get().Cpu("vk: wait for the frame before", perf::FrameLog::Nanoseconds(t0), perf::FrameLog::Nanoseconds(t1));
    static double waited = 0.0, synced = 0.0;
    if (se::JoinFile()) std::fprintf(se::JoinFile(), "M,%d,%.3f,%.3f\n", se::gJoinFrame.load(), g_frameWaitMs - waited, g_syncMs - synced);
    waited = g_frameWaitMs, synced = g_syncMs;
    return true;
}

void StopQueue() {
    if (!g_queue.On()) return;
    g_queue.Stop();
    const double frames = static_cast<double>(std::max<uint64_t>(g_presentsAsked, 1));
    std::printf("## vk queue: the calling thread waited %.2f ms a frame for the frame before, %.2f ms for answers%c", g_frameWaitMs / frames,
                g_syncMs / frames, 10);
    std::vector<std::pair<uint64_t, const char*>> most;
    for (const auto& [slot, s] : g_syncs)
        if (s.second && s.first) most.push_back({s.second, s.first});
    std::sort(most.rbegin(), most.rend());
    for (size_t i = 0; i < most.size() && i < 12; ++i)
        std::printf("## vk queue: %-28s waited for %8.2f times a frame%c", most[i].second, static_cast<double>(most[i].first) / frames, 10);
    std::fflush(stdout);
}

void AddPresentTime(double ms) {
    ++g_callStats[0].calls;
    g_callStats[0].ms += ms;
}

void PrintCallStats() {
    std::vector<CallStat> s;
    double                total = 0.0;
    for (const CallStat& c : g_callStats)
        if (c.calls) {
            s.push_back(c);
            total += c.ms;
        }
    if (s.size() < 2 || !g->frameSerial) return;  // only Present: not profiling
    std::sort(s.begin(), s.end(), [](const CallStat& a, const CallStat& b) { return a.ms > b.ms; });
    const double frames = static_cast<double>(g->frameSerial);
    std::printf("## vk calls: %.2f ms a frame in GL calls and present (%.0f frames)%c", total / frames, frames, 10);
    for (size_t i = 0; i < s.size() && i < 20; ++i)
        std::printf("## vk call %-30s %7.3f ms a frame %8.1f calls a frame %7.2f us each%c", s[i].name, s[i].ms / frames,
                    static_cast<double>(s[i].calls) / frames, 1000.0 * s[i].ms / static_cast<double>(s[i].calls), 10);
    std::fflush(stdout);
}

void DestroyAll() {
    std::vector<GLuint> names;
    for (const auto& [n, t] : g->textures) names.push_back(n);
    for (GLuint n : names) DestroyTexture(n);
    names.clear();
    for (const auto& [n, b] : g->buffers) names.push_back(n);
    for (GLuint n : names) DestroyBuffer(n);
    for (auto& [n, p] : g->programs) DestroyProgram(*p);
    g->programs.clear();
    g_curName = 0, g_curProgram = nullptr;
    g->shaderObjs.clear();
    g->framebuffers.clear();
    g->renderbuffers.clear();
    g->vaos.clear();
    g->queries.clear();
    g->dummies.clear();
    g_deletedShaders.clear();
}

}  // namespace se::vkgl
#endif
