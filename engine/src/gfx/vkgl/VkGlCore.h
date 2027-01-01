#pragma once
// Internals of the Vulkan backend for GL (engine/gfx/VkGl.h). One context, used from the thread
// that would own the GL context. GL objects live in per-kind name tables, as in GL; the GL state
// machine is copied in `State`; Vulkan work is recorded lazily (see docs/renderer/vulkan_port.md).
#if SE_HAS_VULKAN

#include <glad/glad.h>
#include <vulkan/vulkan.h>

#include <RmlUi_Vulkan/vk_mem_alloc.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/gfx/GpuWaits.h"
#include "engine/gfx/VkGl.h"

// S3TC (BC1 to BC3) is an extension's: glad's core header leaves its names out.
#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

namespace se::vkgl {

constexpr int kFrames         = 2;
constexpr int kMaxUnits       = 48;  // texture units
constexpr int kMaxImageUnits  = 16;
constexpr int kMaxBufferSlots = 24;  // indexed UBO / SSBO binding points (GL has 16; past them the backend's own, OverdrawShaders.h)
constexpr int kMaxAttribs     = 16;
constexpr int kMaxDrawBuffers = 8;

// glslang shifts each kind of binding so that GL's separate namespaces (texture units, image units,
// UBO and SSBO binding points) do not collide in the one descriptor set a program has.
constexpr uint32_t kShiftTexture = 0, kShiftImage = 48, kShiftUbo = 64, kShiftSsbo = 80;
// Gives each sampler and storage picture the stages of a program use a binding number of its own. False: too many. (VkGlNumbers.cpp)
bool NumberApart(const std::vector<std::vector<uint32_t>*>& stages);

// Names the backend makes for itself (backbuffer, renderbuffer storage) start here, far from the
// small numbers glGen* hands out.
constexpr GLuint kInternalNames = 0x40000000u;

struct FormatInfo {
    VkFormat           vk         = VK_FORMAT_UNDEFINED;
    uint32_t           texelBytes = 0;
    VkImageAspectFlags aspect     = 0;
    bool               depth = false, stencil = false;
    uint8_t            channels = 0;  // components stored
    uint8_t            kind     = 0;  // 0 unorm/float, 1 sint, 2 uint
    uint8_t            block    = 0;  // compressed: the bytes of a 4x4 block (texelBytes is 0)
};
FormatInfo FormatFor(GLenum internalFormat);

struct SamplerState {
    GLenum minFilter = GL_NEAREST_MIPMAP_LINEAR, magFilter = GL_LINEAR;
    GLenum wrapS = GL_REPEAT, wrapT = GL_REPEAT, wrapR = GL_REPEAT;
    GLenum compareMode = GL_NONE, compareFunc = GL_LEQUAL;
    float  border[4] = {0, 0, 0, 0};
    float  maxAniso  = 1.0f;
    float  lodBias   = 0.0f;
    float  minLod = -1000.0f, maxLod = 1000.0f;
};

struct Texture {
    GLenum             target         = 0;
    GLenum             internalFormat = 0;
    FormatInfo         fmt;
    VkImage            image = VK_NULL_HANDLE;
    VmaAllocation      alloc = nullptr;
    uint32_t           width = 0, height = 0, depth = 1, layers = 1, levels = 1;
    bool               immutable = false;  // glTexStorage*
    int                baseLevel = 0, maxLevel = 1000;
    SamplerState       sampler;
    // What the image is made for, past reading and copying: each has a cost, so an image gets one when it is first used so
    // (UseAsTarget, UseAsStored) and is made anew.
    bool               drawnInto = false, stored = false;
    VkFormat           storedAs = VK_FORMAT_UNDEFINED;  // another format it is written through
    std::unordered_map<uint64_t, VkImageView> views;
    std::string        name;
    PictureTrack       track;  // of the image it has now
    // The last answers of SamplerFor and SampleView, reused while what they came from is unchanged
    // (both ran for every texture of every draw).
    struct SamplerCache {
        SamplerState from;
        uint32_t     kind    = 0;
        VkSampler    sampler = VK_NULL_HANDLE;
        float        bias    = 0.0f;
    };
    mutable SamplerCache smpCache[2];  // [shadow]
    struct ViewCache {
        VkImageViewType type = VK_IMAGE_VIEW_TYPE_2D;
        GLenum          target = 0;
        int             base = 0, max = 0;
        uint32_t        levels = 0, layers = 0;
        VkImageView     view = VK_NULL_HANDLE;  // cleared with the image
    } viewCache;
};

// A place in a buffer the GPU reads: an object's own allocation or a slice of a per-frame ring.
struct Slice {
    VkBuffer     buf    = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint8_t*     ptr    = nullptr;  // mapped, when host-visible
};

struct Buffer {
    VkDeviceSize         size = 0;
    Slice                cur;                  // what draws bind now
    VkBuffer             own      = VK_NULL_HANDLE;  // device-local storage (static buffers)
    VmaAllocation        ownAlloc = nullptr;
    bool                 inRing          = false;  // `cur` is a ring slice (renamed on update)
    uint64_t             ringFrame       = 0;      // frame serial of that slice
    bool                 usedSinceWrite  = false;  // a recorded command reads `cur`
    bool                 gpuWritten      = false;  // bound as SSBO: kept in place
    std::vector<uint8_t> shadow;                   // CPU copy of ring-backed contents
    uint64_t             writeFrame      = 0;      // frame of the last glBufferData / glBufferSubData
    // A dynamic buffer nobody wrote for a few frames: `own` holds `shadow`'s bytes, so it is not
    // copied into the ring every frame. The next write sends it back to the ring.
    bool                 promoted        = false;
    bool                 promoteQueued   = false;
    Track                track;  // of the storage it has now
};

struct IfAny {  // vkgl::BeginIfAny's; no buffer: everything runs
    GLuint      buffer = 0;
    std::size_t at     = 0;
};

struct Attachment {
    GLuint tex     = 0;  // texture name (renderbuffers map to internal texture names)
    int    level   = 0;
    int    layer   = 0;
    bool   layered = false;  // glFramebufferTexture: every layer
};

struct Framebuffer {
    Attachment color[kMaxDrawBuffers];
    Attachment depth;  // depth or depth-stencil
    GLenum     drawBuffers[kMaxDrawBuffers] = {GL_COLOR_ATTACHMENT0};
    int        numDrawBuffers               = 1;
    GLenum     readBuffer                   = GL_COLOR_ATTACHMENT0;
    uint32_t   generation                   = 1;  // bumped on any attachment change
};

struct VertexAttrib {
    bool      enabled = false;
    GLint     size    = 4;
    GLenum    type    = GL_FLOAT;
    bool      normalized = false, integer = false;
    GLsizei   stride  = 0;
    uintptr_t offset  = 0;
    GLuint    buffer  = 0;
    GLuint    divisor = 0;
};

struct VertexArray {
    VertexAttrib attribs[kMaxAttribs];
    GLuint       elementBuffer = 0;
    uint64_t     version       = 0;  // grows with every attribute change
    // BindVertexInput's work for the last programs drawn with it (a mesh goes through the shadow,
    // depth and colour programs every frame), kept while nothing it came from changed: the
    // descriptions, and per binding the buffer (nullptr: the zero buffer).
    struct Baked {
        const void*                           program      = nullptr;
        uint64_t                              version      = ~0ull, bufferEpoch = ~0ull, programEpoch = ~0ull;
        uint32_t                              n            = 0;
        VkVertexInputBindingDescription2EXT   binds[kMaxAttribs];
        VkVertexInputAttributeDescription2EXT attrs[kMaxAttribs];
        Buffer*                               buffers[kMaxAttribs];
        bool                                  hadStorage[kMaxAttribs];
        VkDeviceSize                          offsets[kMaxAttribs];  // in the buffer (or the zero buffer)
    } baked[4];
    uint32_t bakedNext = 0;  // the entry a new program replaces
};

enum class ResKind : uint8_t { Sampler, Image, Ubo, Ssbo, DefaultBlock };

struct Resource {
    ResKind          kind;
    uint32_t         binding = 0;
    uint32_t         count   = 1;
    VkDescriptorType type;
    VkImageViewType  viewType = VK_IMAGE_VIEW_TYPE_2D;
    bool             shadow   = false;
    VkFormat         imageFormat = VK_FORMAT_UNDEFINED;  // storage images
    uint8_t          stages = 0, writtenIn = 0;          // VkShaderStageFlags: those that name it, those that store into it
    std::string      name;
    std::vector<int> slot;  // per element: texture unit, image unit or buffer binding point
};

struct UniformLeaf {
    std::string name;  // without [index]
    uint32_t    offset = 0, arraySize = 0 /* 0: not an array */, arrayStride = 0;
    uint32_t    columns = 1, rows = 1, matrixStride = 0;
    uint8_t     scalar   = 0;  // 0 float, 1 int, 2 uint, 3 bool
    int         resource = -1;  // a sampler or image uniform: its resource
};

struct VertexInput {
    uint32_t location = 0, locations = 1;
    VkFormat format   = VK_FORMAT_R32G32B32A32_SFLOAT;  // what the shader reads (for unset attributes)
    bool     integer  = false;
    std::string name;
};

struct ShaderObj {
    GLenum      type = 0;
    std::string source;
    bool        compiled = false;
    std::string log;
};

struct Program {
    std::vector<GLuint>       shaders;
    bool                      linked = false;
    std::string               log;
    bool                      compute = false;
    VkShaderEXT               vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, cs = VK_NULL_HANDLE;
    VkDescriptorSetLayout     setLayout = VK_NULL_HANDLE;
    VkPipelineLayout          layout    = VK_NULL_HANDLE;
    std::vector<Resource>     resources;  // by binding
    int                       defaultBlock = -1;
    std::vector<uint8_t>      uniforms;
    bool                      uniformsDirty = true;
    uint64_t                  uploadedFrame = ~0ull;
    Slice                     uploaded;
    std::vector<UniformLeaf>  leaves;
    std::unordered_map<std::string, GLint> locations;
    std::vector<VertexInput>  inputs;
    std::unordered_map<std::string, GLint> attribLocations;
    std::string               label;      // glObjectLabel's, if one was given
    uint64_t                  uses = 0;   // draws and dispatches (SE_VK_SHADER_STATS)
    bool                      measured = false;
    std::string               vertexSource, fragmentSource;  // for `counting`
    bool                      writesDepth = false, cutsOut = false, stores = false;  // what its fragment shader does
    std::unique_ptr<Program>  counting;  // the same draws counted (VkGlOverdraw.cpp), made when first asked for
    std::vector<std::pair<int, std::vector<uint32_t>>> spirvKept;  // each stage's code (SE_VK_SHADER_STATS)
};

struct Query {
    GLenum                target = 0;
    std::vector<uint32_t> slots;      // pool slots of this use (more than one when a scope split)
    uint64_t              frame  = 0;  // frame serial the slots belong to
    uint64_t              submit = 0;  // submit serial that holds the commands
    bool                  ready  = false;
    uint64_t              result = 0;
    GLuint                name   = 0;
    uint32_t              uses   = 0;  // how often it was asked (PublishQuery)
};

struct State {
    GLuint program = 0, vao = 0, arrayBuffer = 0, genericUbo = 0, genericSsbo = 0;
    struct Indexed { GLuint buf = 0; GLintptr offset = 0; GLsizeiptr size = 0; };
    Indexed ubo[kMaxBufferSlots], ssbo[kMaxBufferSlots];
    GLuint  activeUnit = 0;
    struct Unit { GLuint tex2D = 0, tex2DArray = 0, tex3D = 0, texCube = 0, texCubeArray = 0, sampler = 0; };
    Unit units[kMaxUnits];
    struct ImageUnit { GLuint tex = 0; GLint level = 0; GLboolean layered = GL_FALSE; GLint layer = 0; GLenum access = GL_READ_ONLY; GLenum format = GL_R32F; };
    ImageUnit images[kMaxImageUnits];
    GLuint  drawFb = 0, readFb = 0, renderbuffer = 0;
    GLint   viewport[4] = {0, 0, 0, 0};
    GLint   scissor[4]  = {0, 0, 0, 0};
    bool    depthTest = false, depthWrite = true, blend = false, cull = false, scissorTest = false;
    bool    polyOffsetFill = false, depthClamp = false, stencilTest = false;
    GLenum  depthFunc = GL_LESS, cullFace = GL_BACK, frontFace = GL_CCW;
    GLenum  blendSrcRGB = GL_ONE, blendDstRGB = GL_ZERO, blendSrcA = GL_ONE, blendDstA = GL_ZERO;
    GLenum  blendEqRGB = GL_FUNC_ADD, blendEqA = GL_FUNC_ADD;
    bool    colorMask[4] = {true, true, true, true};
    float   clearColor[4] = {0, 0, 0, 0};
    float   clearDepth = 1.0f;
    float   polyFactor = 0, polyUnits = 0, lineWidth = 1.0f;
    GLenum  polygonMode = GL_FILL;
    GLint   unpackAlignment = 4, packAlignment = 4, unpackRowLength = 0;
    GLuint  activeOcclusion = 0;
};

struct RingChunk {
    VkBuffer      buf   = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    uint8_t*      ptr   = nullptr;
    VkDeviceSize  size = 0, used = 0;
    int           idle = 0;  // turns of its frame it was not needed in
};

struct FrameRes {
    int join = 0;
    VkCommandPool                      pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer>       cmds;
    size_t                             cmdUsed = 0;
    VkFence                            fence    = VK_NULL_HANDLE;
    VkSemaphore                        acquired = VK_NULL_HANDLE;
    std::vector<RingChunk>             ring;
    size_t                             ringCur = 0;
    std::vector<VkDescriptorPool>      descPools;
    size_t                             descPoolCur = 0;
    std::unordered_map<uint64_t, VkDescriptorSet> sets;
    std::vector<std::function<void()>> deletes;
    uint32_t                           querySlotsUsed[2] = {0, 0};  // timestamp, occlusion
    bool                               submitted = false;  // fence will signal
    uint32_t                           logged    = 0;      // perf::FrameLog's number of this frame
    struct PassQuery {
        const char* pass;
        uint32_t    slot;
    };
    std::vector<PassQuery>             passQueries;  // (VkGlTally.cpp)
    uint32_t                           gpuStart = ~0u, gpuEnd = ~0u;  // timestamp slots of the frame's first and last command
};

struct Scope {
    bool     active = false;
    uint32_t serial = 0;  // another one each time
    GLuint   fb     = 0;
    uint32_t generation = 0;
    uint32_t width = 0, height = 0;
    int      colorCount = 0;          // attachments in VkRenderingInfo (draw buffer order)
    uint32_t layers = 1;
    bool     colorPresent[kMaxDrawBuffers] = {};
    bool     colorIsInt[kMaxDrawBuffers]   = {};  // integer formats: no blending
    bool     hasDepth = false, hasStencil = false;
};

struct Ctx {
    // device
    VkInstance       instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice phys     = VK_NULL_HANDLE;
    VkDevice         dev      = VK_NULL_HANDLE;
    VkQueue          queue    = VK_NULL_HANDLE;
    uint32_t         queueFamily = 0;
    VmaAllocator     vma = nullptr;
    VkPhysicalDeviceProperties props{};
    float            maxAniso = 1.0f;
    bool             customBorder = false;
    bool             conditional  = false;  // VK_EXT_conditional_rendering
    bool             interlock     = false;  // fragment shader interlock and quad operations: what counting overdraw needs
    bool             memoryPriority = false;  // the driver is told what to keep on the card when it is full
    bool             blockTextures = false;  // the device reads BC1 to BC7 (textureCompressionBC)
    // window
    struct GLFWwindow* window = nullptr;
    VkSurfaceKHR     surface   = VK_NULL_HANDLE;
    VkSwapchainKHR   swapchain = VK_NULL_HANDLE;
    VkFormat         swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D       swapExtent{};
    std::vector<VkImage>     swapImages;
    std::vector<VkSemaphore> swapDone;  // per swapchain image
    int              swapInterval = 1;
    std::atomic<bool> swapDirty   = true;  // (the worker finds out, the window's thread acts)
    // The windows beside the main one (PresentTexture), touched by the windows' thread only.
    struct Other {
        VkSurfaceKHR             surface   = VK_NULL_HANDLE;
        VkSwapchainKHR           swapchain = VK_NULL_HANDLE;
        VkExtent2D               extent{};
        std::vector<VkImage>     images;
        std::vector<VkSemaphore> done;                 // per picture
        VkSemaphore              acquired[kFrames]{};  // per frame in flight
        bool                     dirty = true, usable = false;
    };
    std::unordered_map<struct GLFWwindow*, Other> others;
    // frames
    FrameRes         frames[kFrames];
    uint32_t         frameIndex  = 0;
    uint64_t         frameSerial = 1;  // grows by one per Present
    uint64_t         submitSerial = 1; // grows by one per submit; commands recorded now go in this one
    VkCommandBuffer  cmd = VK_NULL_HANDLE;  // being recorded
    VkFence          flushFence = VK_NULL_HANDLE;
    bool             pendingBarrier = false;
    IfAny            ifAny;               // what BeginIfAny asked for
    bool             ifAnyOpen = false;   // ... recorded in `cmd`
    bool             overlap = false, overlapWritten = false;  // between BeginOverlap and EndOverlap; a dispatch in there has written
    Scope            scope;
    // GL objects
    std::unordered_map<GLuint, std::unique_ptr<Texture>>     textures;
    std::unordered_map<GLuint, std::unique_ptr<Buffer>>      buffers;
    std::unordered_map<GLuint, std::unique_ptr<Framebuffer>> framebuffers;
    std::unordered_map<GLuint, GLuint>                       renderbuffers;  // name -> texture name
    std::unordered_map<GLuint, std::unique_ptr<VertexArray>> vaos;
    std::unordered_map<GLuint, std::unique_ptr<Program>>     programs;
    std::unordered_map<GLuint, std::unique_ptr<ShaderObj>>   shaderObjs;
    std::unordered_map<GLuint, std::unique_ptr<Query>>       queries;
    // The textures and buffers by name, as Tex() and Buf() found them (an index, not a hash: they
    // are looked up for every sampler and buffer of every draw); the internal names by their
    // distance from kInternalNames. Filled on first lookup, cleared when the object goes.
    std::vector<Texture*> texIndex, texInternalIndex;
    std::vector<Buffer*>  bufIndex;
    uint64_t bufferEpoch = 0, programEpoch = 0;  // grow when a buffer is deleted / a program linked or deleted
    uint64_t statRenames[3] = {}, statRenameBytes[3] = {};  // ring copies by cause: data, sub data after a draw, new frame
    uint64_t statPromoted = 0, statDemoted = 0;
    std::vector<Buffer*> promoteQueue;  // moved to device memory at the next frame start
    GLuint nextTexture = 1, nextBuffer = 1, nextFb = 1, nextRb = 1, nextVao = 1, nextProgram = 1, nextQuery = 1;
    GLuint nextInternal = kInternalNames;
    Framebuffer defaultFb;  // color = backColor, depth = backDepth
    GLuint backColor = 0, backDepth = 0;
    GLuint frontColor = 0;  // the picture last presented (GL_FRONT); swapped with backColor at Present
    State  st;
    // caches
    std::unordered_map<uint64_t, VkSampler> samplers;
    std::unordered_map<uint64_t, GLuint>    dummies;  // (view type, shadow) -> texture
    VkBuffer        zeroBuf = VK_NULL_HANDLE;  // (0,0,0,1) for attributes a shader reads but no array feeds
    VmaAllocation   zeroAlloc = nullptr;
    VkQueryPool     queryPools[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};  // timestamps, occlusion
    static constexpr uint32_t kQueriesPerFrame = 2048;
    VkQueryPool     passPool       = VK_NULL_HANDLE;  // pipeline statistics, made when first asked for
    bool            passStatistics = false;           // the device has them
    // last state sent to the command buffer (dynamic state is set again after each scope begin)
    bool            dynDirty = true;
    const Program*  boundGraphics = nullptr;
    const Program*  boundCompute  = nullptr;
    uint64_t        boundVertexInputHash = 0;
    // diagnostics: SE_VK_TRACE=<frame> prints that frame's commands, SE_VK_SKIP=<program> skips a program
    double          statGpuMs = 0.0, statWaitMs = 0.0;  // "## vk frame" at exit
    uint64_t        statGpuFrames = 0, statWaitFrames = 0;
    uint64_t        traceFrame  = 0;
    bool            traceOnRead = false;  // SE_VK_TRACE=read: the frame after the first GL_FRONT read
    bool            tracing     = false;
    GLuint          skipProgram = 0;
    bool            profile     = false;  // SE_VK_PROFILE=1
    // extension functions
    PFN_vkCreateShadersEXT                  CreateShadersEXT = nullptr;
    PFN_vkDestroyShaderEXT                  DestroyShaderEXT = nullptr;
    PFN_vkCmdBindShadersEXT                 CmdBindShadersEXT = nullptr;
    // SE_VK_SHADER_STATS=1: what the driver made of each program (VK_KHR_pipeline_executable_properties).
    bool                                          shaderStats = false;
    PFN_vkGetPipelineExecutablePropertiesKHR      GetPipelineExecutablePropertiesKHR = nullptr;
    PFN_vkGetPipelineExecutableStatisticsKHR      GetPipelineExecutableStatisticsKHR = nullptr;
    PFN_vkCmdSetVertexInputEXT              CmdSetVertexInputEXT = nullptr;
    PFN_vkCmdSetPolygonModeEXT              CmdSetPolygonModeEXT = nullptr;
    PFN_vkCmdSetRasterizationSamplesEXT     CmdSetRasterizationSamplesEXT = nullptr;
    PFN_vkCmdSetSampleMaskEXT               CmdSetSampleMaskEXT = nullptr;
    PFN_vkCmdSetAlphaToCoverageEnableEXT    CmdSetAlphaToCoverageEnableEXT = nullptr;
    PFN_vkCmdSetAlphaToOneEnableEXT         CmdSetAlphaToOneEnableEXT = nullptr;
    PFN_vkCmdSetLogicOpEnableEXT            CmdSetLogicOpEnableEXT = nullptr;
    PFN_vkCmdSetColorBlendEnableEXT         CmdSetColorBlendEnableEXT = nullptr;
    PFN_vkCmdSetColorBlendEquationEXT       CmdSetColorBlendEquationEXT = nullptr;
    PFN_vkCmdSetColorWriteMaskEXT           CmdSetColorWriteMaskEXT = nullptr;
    PFN_vkCmdSetDepthClampEnableEXT         CmdSetDepthClampEnableEXT = nullptr;
    PFN_vkCmdSetDepthClipNegativeOneToOneEXT CmdSetDepthClipNegativeOneToOneEXT = nullptr;
    PFN_vkCmdBeginConditionalRenderingEXT    CmdBeginConditionalRenderingEXT    = nullptr;
    PFN_vkCmdEndConditionalRenderingEXT      CmdEndConditionalRenderingEXT      = nullptr;
    PFN_vkSetDebugUtilsObjectNameEXT        SetDebugUtilsObjectNameEXT = nullptr;
    PFN_vkCmdBeginDebugUtilsLabelEXT        CmdBeginDebugUtilsLabelEXT = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT          CmdEndDebugUtilsLabelEXT = nullptr;
};

extern Ctx* g;

// The slot of a name in the index it belongs to (null past what an index may hold).
template <class T>
T** IndexSlot(std::vector<T*>& index, GLuint at, bool grow) {
    if (at >= (1u << 22)) return nullptr;
    if (at >= index.size()) {
        if (!grow) return nullptr;
        index.resize(at + 1 + at / 2, nullptr);
    }
    return &index[at];
}

// --- VkGlSetup.cpp ----------------------------------------------------------------------------
bool DeviceUsable();  // one with what the backend needs, looked for before the window exists
bool CreateInstance(bool validation);
bool PickDevice();
bool CreateDevice();

// --- VkGlDevice.cpp ---------------------------------------------------------------------------
bool            Check(VkResult r, const char* what);  // logs what failed
VkCommandBuffer Cmd();                     // the command buffer being recorded (begun if needed)
void            Barrier(bool dispatch = false);  // full memory barrier if anything wrote since the last one (a dispatch between BeginOverlap and EndOverlap does not wait for those before it in there)
void            MarkWritten();             // the next Barrier() is needed
void            Flush(bool wait);          // submit what is recorded; wait for the GPU when asked
Slice           RingAlloc(VkDeviceSize size, VkDeviceSize align);
void            DeferDelete(std::function<void()> fn);
void            LogOnce(const std::string& what);
void            BackbufferResize(uint32_t w, uint32_t h);
FrameRes&       Frame();
void            PresentFrame(int w, int h, bool queued, uint32_t logged);  // the window's size; queued: on the worker; the frame log's number

// --- VkGlWaits.cpp: which command waits for which -------------------------------------------------
// What the next command touches is told to g_waits; then one of these puts the barrier it needs and numbers it.
extern GpuWaits g_waits;
bool WaitsTracked();  // false (SE_VK_HAZARDS=0, or overdraw being counted): Barrier and MarkWritten, each command waits for all
void NextCommand(std::initializer_list<Use> does);
void NextScope();
void BeforeCopy();    // a copy, fill or blit: the scope has to be ended before g_waits is told what it touches (as Use::Copy)
void AfterCopy();
void RecordBarrier(const VkMemoryBarrier2& mb);

// --- VkGlEntry.cpp: the GL calls' own thread (VkGlQueue.h) --------------------------------------
void StartQueue();
void StopQueue();
void DrainQueue();                    // everything called so far has run
bool QueuePresent(int w, int h);      // false: no such thread
void PublishQuery(const Query& q);    // its answer, to the thread that asks for it

// --- VkGlResources.cpp ------------------------------------------------------------------------
Texture*    Tex(GLuint name);
GLuint      NameOf(const Texture& t);   // its GL name (a search: diagnostics only)
Texture*    BoundTexture(GLenum target);   // on the active unit
Texture*    NewInternalTexture(GLuint* name);
void        TexImage(Texture& t, GLenum target, GLint level, GLenum internalFormat, GLsizei w, GLsizei h,
                     GLsizei d, GLenum format, GLenum type, const void* data);
void        TexStorage(Texture& t, GLenum target, GLsizei levels, GLenum internalFormat, GLsizei w, GLsizei h, GLsizei d);
void        TexSubImage(Texture& t, GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                        GLsizei d, GLenum format, GLenum type, const void* data);
void        GenerateMips(Texture& t);
// Compressed pictures (BC1 to BC5, BC7): the blocks as they are, `size` bytes, one level. Several
// layers of an array: each one's blocks after the last one's.
struct BlockRegion {
    uint32_t level = 0, layer = 0, layers = 1;
    int32_t  x = 0, y = 0;
    uint32_t w = 0, h = 0;
};
void        CompressedTexImage(Texture& t, GLenum target, GLint level, GLenum internalFormat, GLsizei w, GLsizei h,
                               GLsizei size, const void* data);
void        CompressedTexSubImage(Texture& t, GLenum target, const BlockRegion& at, GLsizei size, const void* data);
void        DestroyTexture(GLuint name);
VkImageView View(Texture& t, VkImageViewType type, uint32_t baseLevel, uint32_t levelCount, uint32_t baseLayer,
                 uint32_t layerCount, VkFormat format = VK_FORMAT_UNDEFINED, VkImageAspectFlags aspect = 0);
VkImageView SampleView(Texture& t, VkImageViewType type);
void        UseAsTarget(GLuint name);                  // a framebuffer holds it
void        UseAsStored(GLuint name, VkFormat format);  // an image unit holds it, seen as this format
VkSampler   SamplerFor(const Texture& t, bool shadow, GLuint samplerObject);
GLuint      Dummy(VkImageViewType type, bool shadow);
void        ReadImage(Texture& t, uint32_t level, uint32_t layer, int x, int y, int w, int h, GLenum format,
                      GLenum type, void* dst, GLint packAlignment);

// --- VkGlBuffers.cpp --------------------------------------------------------------------------
Buffer*     Buf(GLuint name);
void        BufferData(Buffer& b, GLsizeiptr size, const void* data, GLenum usage);
void        BufferSubData(Buffer& b, GLintptr offset, GLsizeiptr size, const void* data);
void        UseBuffer(Buffer& b);           // a recorded command reads it from now on
void        PinForWrite(Buffer& b);         // shaders write it: keep it in device memory, in place
void        PromoteStableBuffers();         // frame start: queued ring buffers still unwritten go to device memory
void        DestroyBuffer(GLuint name);
// glGetBufferSubData: waits for the GPU, then copies `size` bytes from `offset` of `b` to `dst`.
void        ReadBuffer(Buffer& b, GLintptr offset, GLsizeiptr size, void* dst);
void        ReadBufferLater(Buffer& b, const std::shared_ptr<Arrival>& out);

// --- framebuffers and vertex arrays (VkGlResources.cpp)
Framebuffer* Fb(GLuint name);              // 0: the default framebuffer
VertexArray* Vao(GLuint name);

// --- VkGlProgram.cpp --------------------------------------------------------------------------
void        CompileShader(ShaderObj& s);
void        LinkProgram(Program& p);
void        LinkSources(Program& p, const std::vector<GLenum>& types, const std::vector<std::string>& sources);
void        PrintShaderStats();
void        FrameTimestamp(bool end);      // the frame's first (end=false) or last command
void        FrameTimeCollect(FrameRes& f);  // after its fence: the frame's GPU time into the totals
void        PrintFrameStats();
void        AddPresentTime(double ms);    // SE_VK_PROFILE
void        PrintCallStats();             // "## vk call ..." when SE_VK_PROFILE=1
void        PrintProgramStatistics();     // "## vk shader stats ..." when SE_VK_SHADER_STATS=1
void        MeasureProgram(GLuint name, Program& p);  // (SE_VK_SHADER_STATS) before a program goes
void        AskMemoryBudget();            // from the driver, for MemoryBudget: every few frames
void        PrintMemory();                // "## vk memory: ..." at the frame SE_VK_MEMORY names
void        PrintDrawSections();          // "## vk draw ..." when SE_VK_PROFILE=1             // "## vk frame: ..."  // "## vk shaders: ..." (programs, cache hits, glslang and driver time)
void        DestroyProgram(Program& p);
void        SetUniform(Program& p, GLint location, int components, int count, const float* f, const GLint* i,
                       bool matrix);
GLint       UniformLocation(Program& p, const char* name);

// --- VkGlTally.cpp: what each pass asked for, and who holds the memory ----------------------------
struct PassTally {
    uint32_t draws = 0, indirect = 0, dispatches = 0, targets = 0, copies = 0, barriers = 0;
    uint64_t triangles = 0, uploaded = 0;  // triangles: of the draws whose count the CPU knows; uploaded: bytes
    uint32_t width = 0, height = 0;        // the largest target drawn into
};
extern PassTally g_tally;
void TallyDraw(GLenum mode, uint64_t vertices, uint64_t instances);
void TallyTarget(uint32_t width, uint32_t height);
void TallyBegin(uint32_t frame);  // PassesBegin and PassEnd, on the worker
void TallyEnd(const char* pass);
void TallyMemory(bool last);      // LogMemory, on the worker
void TallyPause();       // before the command buffer ends
void TallyResume();      // a new one has begun
void TallyFrameEnd();    // before the frame's last timestamp
void TallyCollect(FrameRes& f);  // after its fence
// `site`: perf::CallSites' number of who asked; `what`: its name when nobody did.
void MemoryTaken(VmaAllocation a, uint32_t site, const char* what);
void MemoryGiven(VmaAllocation a);
extern uint32_t g_site;  // who asked for what is made now

// --- VkGlDescriptors.cpp ----------------------------------------------------------------------
void        Prepare(Program& p);  // the buffers it reads and its uniforms brought up to date: outside a scope, since that may copy
bool        BindDescriptors(Program& p, VkPipelineBindPoint point);  // false: it cannot run with what is bound

// --- VkGlDraw.cpp -----------------------------------------------------------------------------
void        EndScope();
void        SetIfAny(IfAny asked);
void        PauseIfAny(bool paused);
void        CloseIfAny();
bool        EnsureScope();
void        Draw(GLenum mode, GLint first, GLsizei count, GLenum indexType, const void* indices,
                 GLsizei instances, GLint baseVertex, bool indexed);
// glDrawArraysIndirect: one command (count, instances, first, first instance) read by the GPU from
// `commands` (the bound GL_DRAW_INDIRECT_BUFFER) at byte `offset`.
void        DrawArraysIndirect(GLenum mode, Buffer* commands, GLintptr offset);
// glDrawElementsIndirect: the same with the bound vertex array's indices (count, instances, first
// index, base vertex, first instance).
void        DrawElementsIndirect(GLenum mode, GLenum indexType, Buffer* commands, GLintptr offset);
// With `commands` (the bound GL_DISPATCH_INDIRECT_BUFFER): the groups' counts read by the GPU from it
// at byte `offset`, not x, y, z.
void        Dispatch(GLuint x, GLuint y, GLuint z, Buffer* commands = nullptr, GLintptr offset = 0);
void        DispatchProgram(Program& p, GLuint x, GLuint y, GLuint z);
void        Clear(GLbitfield mask);
void        ClearBuffer(GLenum buffer, GLint drawbuffer, const GLfloat* value);
void        ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* dst);
void        QueryBegin(Query& q);
void        QueryEnd(Query& q);
void        QueryTimestamp(Query& q);
bool        QueryResult(Query& q, bool wait);
void        OnScopeEnd();                  // occlusion query split bookkeeping
void        FrameBegin();                  // after the fence of the reused frame: queries
void        CopyImage(Texture& src, GLint srcLevel, GLint sx, GLint sy, GLint sz, Texture& dst, GLint dstLevel,
                      GLint dx, GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei d);

// --- diagnostics (VkGlDraw.cpp) -----------------------------------------------------------------
void        Trace(const char* fmt, ...);   // a "## vk" line, only in the traced frame
std::string TexDesc(GLuint name);
void        TraceFlush();                  // pending "N draws" line

// --- VkGlPixels.cpp (and FormatFor) -------------------------------------------------------------
VkFormatFeatureFlags Features(VkFormat f);  // of an optimally tiled image
// Rows of client pixels into tightly packed texels, and such texels into rows of client pixels.
void     ConvertIn(const uint8_t* src, GLenum format, GLenum type, GLint align, uint32_t w, uint32_t h, uint32_t d, const FormatInfo& fmt, uint8_t* dst);
void     ConvertOut(const uint8_t* src, const FormatInfo& fmt, GLenum format, GLenum type, GLint align, uint32_t w, uint32_t h, uint8_t* dst);
uint16_t FloatToHalf(float f);
// Bytes of client memory a picture of `rows` rows (all its layers) is read from, by how `packed` has its rows lie.
size_t   ClientImageBytes(const State& packed, GLenum format, GLenum type, GLsizei w, size_t rows);
float    HalfToFloat(uint16_t h);
VkCompareOp CompareOp(GLenum f);

}  // namespace se::vkgl

#endif
