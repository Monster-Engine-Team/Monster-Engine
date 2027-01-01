// Vulkan device, window swapchain, frames in flight, per-frame ring memory, submission and present
// for the GL-on-Vulkan backend.
#include "engine/renderer/GpuMarks.h"
#include "engine/perf/FrameLog.h"
#include "engine/gfx/VkGl.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>

#if SE_HAS_VULKAN
#include "VkGlCore.h"
#include "VkGlOverdraw.h"
#define GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "engine/Log.h"

// The precompiled header brings glfw3.h in before vulkan.h, which hides GLFW's Vulkan functions.
extern "C" VkResult glfwCreateWindowSurface(VkInstance, GLFWwindow*, const VkAllocationCallbacks*, VkSurfaceKHR*);
#endif

namespace se::vkgl {

#if !SE_HAS_VULKAN
bool Requested() { return false; }
void SetWindowHints() {}
bool Install(GLFWwindow*) { return false; }
bool Active() { return false; }
void BeginOverlap() {}
void EndOverlap() {}
void BeginIfAny(unsigned, std::size_t) {}
void EndIfAny() {}
EvenIfNone::EvenIfNone() {}
EvenIfNone::~EvenIfNone() {}
void SetSurfaceLodBias(float) {}
void Present() {}
void PresentTexture(GLFWwindow*, unsigned) {}
void ForgetWindow(GLFWwindow*) {}
void SetSwapInterval(int) {}
void Shutdown() {}
void PassesBegin(uint32_t) {}
void ReadLater(unsigned, const std::shared_ptr<Arrival>&) {}
void PassEnd(const char*) {}
void LogMemory(bool) {}
MemoryUse MemoryBudget() { return {}; }
}  // namespace se::vkgl
#else

Ctx* g = nullptr;
void* GetProc(const char* name);  // VkGlEntry.cpp
void  DestroyAll();               // VkGlEntry.cpp: GL objects still alive at shutdown

bool Check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return true;
    SE_LOG_ERROR("[vkgl] {} failed: VkResult {}", what, static_cast<int>(r));
    return false;
}

namespace {

constexpr VkDeviceSize kRingChunk = 32ull << 20;
constexpr int          kRingIdle  = 2;   // turns of a frame without use before a chunk is given back

void DestroySwapchainParts() {
    for (VkSemaphore s : g->swapDone) vkDestroySemaphore(g->dev, s, nullptr);
    g->swapDone.clear();
    g->swapImages.clear();
}

// A window's surface with pictures to show. Null (and `extent` empty): the window is minimised.
bool NewSwapchain(GLFWwindow* window, VkSurfaceKHR surface, int interval, VkSwapchainKHR old, VkSwapchainKHR& made,
                  VkFormat& format, VkExtent2D& extent) {
    made = VK_NULL_HANDLE;
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->phys, surface, &caps);
    extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        int w = 0, h = 0;
        glfwGetFramebufferSize(window, &w, &h);
        extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    }
    if (extent.width == 0 || extent.height == 0) return true;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, surface, &n, formats.data());
    VkSurfaceFormatKHR fmt = formats[0];
    for (const auto& f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            fmt = f;
            break;
        }
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, surface, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (interval == 0) {
        for (VkPresentModeKHR m : modes)
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
        if (mode == VK_PRESENT_MODE_FIFO_KHR)
            for (VkPresentModeKHR m : modes)
                if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
    }
    uint32_t count = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface          = surface;
    ci.minImageCount    = count;
    ci.imageFormat      = fmt.format;
    ci.imageColorSpace  = fmt.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform     = caps.currentTransform;
    ci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode      = mode;
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = old;
    format              = fmt.format;
    return Check(vkCreateSwapchainKHR(g->dev, &ci, nullptr, &made), "vkCreateSwapchainKHR");
}

// Its pictures, and a semaphore for each.
void SwapchainParts(VkSwapchainKHR sc, std::vector<VkImage>& images, std::vector<VkSemaphore>& done) {
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(g->dev, sc, &n, nullptr);
    images.resize(n);
    vkGetSwapchainImagesKHR(g->dev, sc, &n, images.data());
    done.resize(n);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : done) vkCreateSemaphore(g->dev, &si, nullptr, &s);
}

bool CreateSwapchain() {
    SE_FRAME_SCOPE("vk: make swapchain");
    vkDeviceWaitIdle(g->dev);
    VkSwapchainKHR sc     = VK_NULL_HANDLE;
    VkFormat       format = g->swapFormat;
    VkExtent2D     extent{};
    g->swapDirty = false;
    if (!NewSwapchain(g->window, g->surface, g->swapInterval, g->swapchain, sc, format, extent)) return false;
    g->swapExtent = extent;
    if (!sc) return true;  // minimised
    if (g->swapchain) vkDestroySwapchainKHR(g->dev, g->swapchain, nullptr);
    DestroySwapchainParts();
    g->swapchain  = sc;
    g->swapFormat = format;
    SwapchainParts(sc, g->swapImages, g->swapDone);
    return true;
}

bool CreateFrames() {
    for (FrameRes& f : g->frames) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pi.queueFamilyIndex = g->queueFamily;
        if (!Check(vkCreateCommandPool(g->dev, &pi, nullptr, &f.pool), "vkCreateCommandPool")) return false;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(g->dev, &fi, nullptr, &f.fence);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(g->dev, &si, nullptr, &f.acquired);
    }
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(g->dev, &fi, nullptr, &g->flushFence);
    for (int i = 0; i < 2; ++i) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType  = i == 0 ? VK_QUERY_TYPE_TIMESTAMP : VK_QUERY_TYPE_OCCLUSION;
        qi.queryCount = Ctx::kQueriesPerFrame * kFrames;
        vkCreateQueryPool(g->dev, &qi, nullptr, &g->queryPools[i]);
        vkResetQueryPool(g->dev, g->queryPools[i], 0, qi.queryCount);
    }
    // Attributes a shader reads that no array feeds read GL's default (0, 0, 0, 1).
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = 64;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (!Check(vmaCreateBuffer(g->vma, &bi, &ac, &g->zeroBuf, &g->zeroAlloc, &info), "zero buffer")) return false;
    const float fz[4] = {0, 0, 0, 1};
    const int   iz[4] = {0, 0, 0, 1};
    std::memcpy(info.pMappedData, fz, 16);
    std::memcpy(static_cast<uint8_t*>(info.pMappedData) + 16, iz, 16);
    return true;
}

}  // namespace

void SetWindowHints() { glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API); }

bool Active() { return g != nullptr; }

FrameRes& Frame() { return g->frames[g->frameIndex]; }

void LogOnce(const std::string& what) {
    static std::mutex            lock;  // (the calling thread asks too)
    static std::set<std::string> seen;
    std::lock_guard              held(lock);
    if (seen.size() < 2048 && seen.insert(what).second) SE_LOG_WARN("[vkgl] {}", what);
}

void DeferDelete(std::function<void()> fn) { Frame().deletes.push_back(std::move(fn)); }

VkCommandBuffer Cmd() {
    if (g->cmd) return g->cmd;
    FrameRes& f = Frame();
    if (f.cmdUsed == f.cmds.size()) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool        = f.pool;
        ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer c     = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(g->dev, &ai, &c);
        f.cmds.push_back(c);
    }
    g->cmd = f.cmds[f.cmdUsed++];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g->cmd, &bi);
    g->dynDirty             = true;
    g->boundGraphics        = nullptr;
    g->boundCompute         = nullptr;
    g->boundVertexInputHash = 0;
    TallyResume();
    g->pendingBarrier       = true;  // order against whatever the queue ran before
    return g->cmd;
}

void MarkWritten() { g->pendingBarrier = true; }

void Barrier(bool dispatch) {
    if (g->overlapWritten && !dispatch) g->pendingBarrier = true;  // (a copy or a draw waits for them)
    if (!g->pendingBarrier && !g_waits.WorkSinceAll()) return;
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    RecordBarrier(mb);
    g->pendingBarrier = g->overlapWritten = false;
    g_waits.AllDone();
}

namespace {
void Submit(VkFence fence, VkSemaphore wait, VkSemaphore signal) {
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    VkSemaphoreSubmitInfo     wi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSemaphoreSubmitInfo     si{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSubmitInfo2             sub{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    if (g->cmd) {
        TallyPause();
        g->ifAny = {};
        CloseIfAny();
        vkEndCommandBuffer(g->cmd);
        cbi.commandBuffer          = g->cmd;
        sub.commandBufferInfoCount = 1;
        sub.pCommandBufferInfos    = &cbi;
    }
    if (wait) {
        wi.semaphore                = wait;
        wi.stageMask                = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        sub.waitSemaphoreInfoCount  = 1;
        sub.pWaitSemaphoreInfos     = &wi;
    }
    if (signal) {
        si.semaphore                 = signal;
        si.stageMask                 = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        sub.signalSemaphoreInfoCount = 1;
        sub.pSignalSemaphoreInfos    = &si;
    }
    Check(vkQueueSubmit2(g->queue, 1, &sub, fence), "vkQueueSubmit2");
    g->cmd = VK_NULL_HANDLE;
    ++g->submitSerial;
}
}  // namespace

void Flush(bool wait) {
    EndScope();
    if (!g->cmd && !wait) return;
    Submit(wait ? g->flushFence : VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);
    if (wait) {
        vkWaitForFences(g->dev, 1, &g->flushFence, VK_TRUE, UINT64_MAX);
        vkResetFences(g->dev, 1, &g->flushFence);
    }
}

Slice RingAlloc(VkDeviceSize size, VkDeviceSize align) {
    FrameRes& f = Frame();
    if (align < 16) align = 16;
    for (;;) {
        if (f.ringCur < f.ring.size()) {
            RingChunk&   c   = f.ring[f.ringCur];
            VkDeviceSize off = (c.used + align - 1) / align * align;
            if (off + size <= c.size) {
                c.used = off + size;
                return {c.buf, off, c.ptr + off};
            }
            ++f.ringCur;
            continue;
        }
        RingChunk          c;
        c.size = std::max(kRingChunk, (size + 0xFFFF) & ~VkDeviceSize(0xFFFF));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size  = c.size;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ac{};
        ac.usage = VMA_MEMORY_USAGE_AUTO;
        ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        if (!Check(vmaCreateBuffer(g->vma, &bi, &ac, &c.buf, &c.alloc, &info), "ring chunk")) return {};
        c.ptr = static_cast<uint8_t*>(info.pMappedData);
        VkMemoryPropertyFlags where = 0;
        vmaGetMemoryTypeProperties(g->vma, info.memoryType, &where);
        MemoryTaken(c.alloc, 0, where & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "upload ring" : "upload ring (in system memory)");
        f.ring.push_back(c);
        f.ringCur = f.ring.size() - 1;
    }
}

void BackbufferResize(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return;
    Texture* c = g->backColor ? Tex(g->backColor) : nullptr;
    if (c && c->width == w && c->height == h) return;
    if (!g->backColor) {
        NewInternalTexture(&g->backColor);
        NewInternalTexture(&g->frontColor);
        NewInternalTexture(&g->backDepth);
        Tex(g->backColor)->name  = "backbuffer color";
        Tex(g->frontColor)->name = "frontbuffer color";
        Tex(g->backDepth)->name  = "backbuffer depth";
        UseAsTarget(g->backColor);
        UseAsTarget(g->frontColor);
    }
    TexImage(*Tex(g->backColor), GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    TexImage(*Tex(g->frontColor), GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    TexImage(*Tex(g->backDepth), GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w, h, 1, GL_DEPTH_STENCIL,
             GL_UNSIGNED_INT_24_8, nullptr);
    g->defaultFb.color[0].tex = g->backColor;
    g->defaultFb.depth.tex    = g->backDepth;
    g->defaultFb.generation++;
}

// Vulkan unless SE_GFX=gl (or opengl), or no device can run the backend. Decided once.
bool Requested() {
    static const bool on = [] {
        const char* v = std::getenv("SE_GFX");
        if (v && (std::strcmp(v, "gl") == 0 || std::strcmp(v, "opengl") == 0)) return false;
        if (DeviceUsable()) return true;
        SE_LOG_WARN("[vkgl] running on OpenGL instead");
        return false;
    }();
    return on;
}

bool Install(GLFWwindow* window) {
    if (g) return true;
    g         = new Ctx();
    g->window = window;
    const char* val = std::getenv("SE_VK_VALIDATION");
    const bool  validation = val && val[0] == '1';
    bool ok = CreateInstance(validation) &&
              Check(glfwCreateWindowSurface(g->instance, window, nullptr, &g->surface), "glfwCreateWindowSurface") &&
              PickDevice() && CreateDevice() && CreateFrames() && CreateSwapchain();
    if (!ok) {
        Shutdown();
        return false;
    }
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    g->defaultFb.drawBuffers[0] = GL_BACK;
    g->defaultFb.readBuffer     = GL_BACK;
    BackbufferResize(static_cast<uint32_t>(std::max(w, 1)), static_cast<uint32_t>(std::max(h, 1)));
    g->st.viewport[2] = g->st.scissor[2] = w;
    g->st.viewport[3] = g->st.scissor[3] = h;
    g->vaos[0]        = std::make_unique<VertexArray>();
    if (const char* t = std::getenv("SE_VK_TRACE")) {
        g->traceOnRead = std::strcmp(t, "read") == 0;
        g->traceFrame  = std::strtoull(t, nullptr, 10);
    }
    if (const char* s = std::getenv("SE_VK_SKIP")) g->skipProgram = static_cast<GLuint>(std::strtoul(s, nullptr, 10));
    if (const char* s = std::getenv("SE_VK_PROFILE")) g->profile = s[0] == '1';
    AskMemoryBudget();
    StartQueue();
    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(&GetProc))) {
        SE_LOG_ERROR("[vkgl] glad refused the Vulkan backend's GL entry points");
        Shutdown();
        return false;
    }
    SE_LOG_WARN("[vkgl] GL calls run on Vulkan (SE_GFX=gl for OpenGL){}", validation ? ", validation on" : "");
    return true;
}

void SetSwapInterval(int interval) {
    if (!g) return;
    DrainQueue();
    if (interval != g->swapInterval) {
        g->swapInterval = interval;
        g->swapDirty    = true;
    }
}

void Present() {
    if (!g) return;
    int w = 0, h = 0;
    glfwGetFramebufferSize(g->window, &w, &h);
    // A new swapchain is made by the window's own thread: the driver may send the window messages.
    static int lastW = -1, lastH = -1;
    const bool same = w == lastW && h == lastH && !g->swapDirty;
    lastW = w, lastH = h;
    if (same && QueuePresent(w, h)) {
        ++se::gJoinFrame;
        return;
    }
    DrainQueue();
    PresentFrame(w, h, false, perf::FrameLog::Get().Frame());
    ++se::gJoinFrame;
}

namespace {
void BlitToWindow(VkCommandBuffer c, const Texture& src, VkImage image, VkExtent2D extent) {
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask     = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.dstStageMask     = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.dstAccessMask    = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.image            = image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers    = &ib;
    vkCmdPipelineBarrier2(c, &di);
    // The backbuffer holds GL's rows (bottom first); the window wants the top first.
    VkImageBlit bl{};
    bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.srcOffsets[0]  = {0, static_cast<int32_t>(src.height), 0};
    bl.srcOffsets[1]  = {static_cast<int32_t>(src.width), 0, 1};
    bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.dstOffsets[0]  = {0, 0, 0};
    bl.dstOffsets[1]  = {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), 1};
    vkCmdBlitImage(c, src.image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &bl, VK_FILTER_NEAREST);
    ib.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.dstStageMask  = VK_PIPELINE_STAGE_2_NONE;
    ib.dstAccessMask = 0;
    ib.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier2(c, &di);
    MarkWritten();
}

void DropWindow(Ctx::Other& o) {
    for (VkSemaphore s : o.done) vkDestroySemaphore(g->dev, s, nullptr);
    for (VkSemaphore s : o.acquired)
        if (s) vkDestroySemaphore(g->dev, s, nullptr);
    if (o.swapchain) vkDestroySwapchainKHR(g->dev, o.swapchain, nullptr);
    if (o.surface) vkDestroySurfaceKHR(g->instance, o.surface, nullptr);
}

bool RemakeSwapchain(GLFWwindow* window, Ctx::Other& o) {
    if (o.swapchain) vkDeviceWaitIdle(g->dev);
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkFormat       format;
    if (!NewSwapchain(window, o.surface, 0, o.swapchain, sc, format, o.extent) || !sc) return false;
    if (o.swapchain) vkDestroySwapchainKHR(g->dev, o.swapchain, nullptr);
    for (VkSemaphore s : o.done) vkDestroySemaphore(g->dev, s, nullptr);
    o.swapchain = sc;
    o.dirty     = false;
    SwapchainParts(sc, o.images, o.done);
    return true;
}
}  // namespace

void PresentTexture(GLFWwindow* window, unsigned texture) {
    if (!g) return;
    DrainQueue();
    EndScope();
    auto [it, fresh] = g->others.try_emplace(window);
    Ctx::Other& o    = it->second;
    if (fresh) {
        VkBool32 can = VK_FALSE;
        if (Check(glfwCreateWindowSurface(g->instance, window, nullptr, &o.surface), "glfwCreateWindowSurface"))
            vkGetPhysicalDeviceSurfaceSupportKHR(g->phys, g->queueFamily, o.surface, &can);
        o.usable = can;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : o.acquired) vkCreateSemaphore(g->dev, &si, nullptr, &s);
    }
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    Texture* src = Tex(texture);
    if (!o.usable || !src || w <= 0 || h <= 0) return;
    if (static_cast<uint32_t>(w) != o.extent.width || static_cast<uint32_t>(h) != o.extent.height) o.dirty = true;
    // (One semaphore a frame: this slot's last one was waited for before the frame began.)
    VkSemaphore acquired = o.acquired[g->frameIndex];
    uint32_t    idx      = 0;
    VkResult    r        = VK_ERROR_OUT_OF_DATE_KHR;
    for (int i = 0; i < 2 && r == VK_ERROR_OUT_OF_DATE_KHR; ++i) {
        if ((o.dirty || i) && !RemakeSwapchain(window, o)) return;
        r = vkAcquireNextImageKHR(g->dev, o.swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &idx);
    }
    if (r != VK_SUCCESS) o.dirty = true;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return;
    VkCommandBuffer c = Cmd();
    Barrier();
    BlitToWindow(c, *src, o.images[idx], o.extent);
    Submit(VK_NULL_HANDLE, acquired, o.done[idx]);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &o.done[idx];
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &o.swapchain;
    pi.pImageIndices      = &idx;
    if (vkQueuePresentKHR(g->queue, &pi) != VK_SUCCESS) o.dirty = true;
}

void ForgetWindow(GLFWwindow* window) {
    if (!g) return;
    auto it = g->others.find(window);
    if (it == g->others.end()) return;
    DrainQueue();
    vkDeviceWaitIdle(g->dev);
    DropWindow(it->second);
    g->others.erase(it);
}

// Loading takes chunks by the dozen. Kept, they fill the card, and what is drawn may then lie in the system's memory.
static void GiveBackRing(FrameRes& f) {
    for (size_t i = 0; i < f.ring.size(); ++i) f.ring[i].idle = i <= f.ringCur ? 0 : f.ring[i].idle + 1;
    while (!f.ring.empty() && f.ring.back().idle > kRingIdle) {
        MemoryGiven(f.ring.back().alloc);
        vmaDestroyBuffer(g->vma, f.ring.back().buf, f.ring.back().alloc);
        f.ring.pop_back();
    }
}

void PresentFrame(int w, int h, bool queued, uint32_t logged) {
    const auto presentStart = std::chrono::steady_clock::now();
    static int  presented    = 0;
    const auto  since        = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count(); };
    double      acquired = 0.0, submitted = 0.0, shown = 0.0;
    ++presented;
    EndScope();
    if (g->swapDirty || static_cast<uint32_t>(w) != g->swapExtent.width || static_cast<uint32_t>(h) != g->swapExtent.height) {
        if (queued) g->swapDirty = true;  // (the next Present makes it)
        else CreateSwapchain();
    }
    FrameRes& f      = Frame();
    uint32_t  idx    = 0;
    bool      have   = false;
    if (g->swapchain && g->swapExtent.width && g->swapExtent.height && !(queued && g->swapDirty)) {
        SE_FRAME_SCOPE("vk: acquire image");
        VkResult r = vkAcquireNextImageKHR(g->dev, g->swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &idx);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) have = true;
        if (r != VK_SUCCESS) g->swapDirty = true;
    }
    acquired = since();
    overdraw::FrameEnd();
    VkCommandBuffer c = Cmd();
    if (have) {
        Barrier();
        BlitToWindow(c, *Tex(g->backColor), g->swapImages[idx], g->swapExtent);
    }
    TallyFrameEnd();
    FrameTimestamp(true);
    Submit(f.fence, have ? f.acquired : VK_NULL_HANDLE, have ? g->swapDone[idx] : VK_NULL_HANDLE);
    f.submitted = true;
    submitted = since();
    f.logged    = logged;
    // Double buffering as GL has it: the picture just shown is GL_FRONT, the other one is drawn next.
    std::swap(g->backColor, g->frontColor);
    g->defaultFb.color[0].tex = g->backColor;
    g->defaultFb.generation++;
    if (have) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores    = &g->swapDone[idx];
        pi.swapchainCount     = 1;
        pi.pSwapchains        = &g->swapchain;
        pi.pImageIndices      = &idx;
        SE_FRAME_SCOPE("vk: queue present");
        VkResult r            = vkQueuePresentKHR(g->queue, &pi);
        if (r != VK_SUCCESS) g->swapDirty = true;
    }
    shown = since();
    // The next frame reuses the oldest slot: wait for its commands, then free what it held.
    g->frameIndex = (g->frameIndex + 1) % kFrames;
    if (g->tracing) {
        TraceFlush();
        Trace("end of frame %llu", static_cast<unsigned long long>(g->frameSerial));
    }
    ++g->frameSerial;
    AskMemoryBudget();
    PrintMemory();
    g->tracing = g->traceFrame && g->frameSerial == g->traceFrame;
    if (g->tracing) Trace("frame %llu (backbuffer t%u, front t%u)", static_cast<unsigned long long>(g->frameSerial), g->backColor, g->frontColor);
    FrameRes& n = Frame();
    if (n.submitted) {
        const auto t0 = std::chrono::steady_clock::now();
        vkWaitForFences(g->dev, 1, &n.fence, VK_TRUE, UINT64_MAX);
        const auto t1 = std::chrono::steady_clock::now();
        g->statWaitMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
        ++g->statWaitFrames;
        if (se::JoinFile()) std::fprintf(se::JoinFile(), "W,%d,%.3f,%.3f,%.3f,%.3f\n", presented, acquired, submitted - acquired, shown - submitted, since() - shown);
        n.join = presented + 1 - kFrames;
        perf::FrameLog::Get().CpuOf(n.logged, "vk: wait for the GPU", perf::FrameLog::Nanoseconds(t0), perf::FrameLog::Nanoseconds(t1));
        vkResetFences(g->dev, 1, &n.fence);
        n.submitted = false;
        FrameTimeCollect(n);
    }
    FrameBegin();
    TallyCollect(n);
    overdraw::Collect(g->frameIndex, n.logged);
    for (auto& fn : n.deletes) fn();
    n.deletes.clear();
    vkResetCommandPool(g->dev, n.pool, 0);
    n.cmdUsed = 0;
    GiveBackRing(n);
    for (RingChunk& rc : n.ring) rc.used = 0;
    n.ringCur = 0;
    for (VkDescriptorPool p : n.descPools) vkResetDescriptorPool(g->dev, p, 0);
    n.descPoolCur = 0;
    n.sets.clear();
    if (w > 0 && h > 0) BackbufferResize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    FrameTimestamp(false);
    PromoteStableBuffers();
    overdraw::FrameBegin(static_cast<uint32_t>(std::max(w, 0)), static_cast<uint32_t>(std::max(h, 0)));
    AddPresentTime(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count());
}

namespace {
// After shutdown glad points here: GL calls made while the engine tears down do nothing.
const GLubyte* APIENTRY DeadGetString(GLenum) { return reinterpret_cast<const GLubyte*>("4.6.0 vkgl (shut down)"); }
uintptr_t APIENTRY      DeadCall() { return 0; }
void*                   DeadProc(const char* name) {
    return std::strcmp(name, "glGetString") == 0 ? reinterpret_cast<void*>(&DeadGetString) : reinterpret_cast<void*>(&DeadCall);
}
}  // namespace

void Shutdown() {
    if (!g) return;
    StopQueue();
    PrintShaderStats();
    PrintProgramStatistics();
    PrintFrameStats();
    PrintCallStats();
    PrintDrawSections();
    if (g->dev) {
        if (g->cmd) Flush(true);
        vkDeviceWaitIdle(g->dev);
        overdraw::Release();
        DestroyAll();
        for (FrameRes& f : g->frames) {
            for (auto& fn : f.deletes) fn();
            f.deletes.clear();
            for (RingChunk& rc : f.ring) vmaDestroyBuffer(g->vma, rc.buf, rc.alloc);
            for (VkDescriptorPool p : f.descPools) vkDestroyDescriptorPool(g->dev, p, nullptr);
            if (f.pool) vkDestroyCommandPool(g->dev, f.pool, nullptr);
            if (f.fence) vkDestroyFence(g->dev, f.fence, nullptr);
            if (f.acquired) vkDestroySemaphore(g->dev, f.acquired, nullptr);
        }
        for (auto& [k, s] : g->samplers) vkDestroySampler(g->dev, s, nullptr);
        for (VkQueryPool p : g->queryPools)
            if (p) vkDestroyQueryPool(g->dev, p, nullptr);
        if (g->passPool) vkDestroyQueryPool(g->dev, g->passPool, nullptr);
        if (g->zeroBuf) vmaDestroyBuffer(g->vma, g->zeroBuf, g->zeroAlloc);
        if (g->flushFence) vkDestroyFence(g->dev, g->flushFence, nullptr);
        for (auto& [window, o] : g->others) DropWindow(o);
        g->others.clear();
        DestroySwapchainParts();
        if (g->swapchain) vkDestroySwapchainKHR(g->dev, g->swapchain, nullptr);
        if (g->vma) vmaDestroyAllocator(g->vma);
        vkDestroyDevice(g->dev, nullptr);
    }
    if (g->surface) vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
    if (g->messenger) {
        auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g->instance, "vkDestroyDebugUtilsMessengerEXT");
        if (destroy) destroy(g->instance, g->messenger, nullptr);
    }
    if (g->instance) vkDestroyInstance(g->instance, nullptr);
    delete g;
    g = nullptr;
    gladLoadGLLoader(reinterpret_cast<GLADloadproc>(&DeadProc));
}

}  // namespace se::vkgl

#endif
