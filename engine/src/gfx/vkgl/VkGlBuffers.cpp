// Buffers for the GL-on-Vulkan backend: in the card's memory, or a slice of the frame's ring while the CPU keeps writing them.
#if SE_HAS_VULKAN
#include <algorithm>
#include <cstring>

#include "VkGlCore.h"
#include "engine/Log.h"
#include "engine/perf/FrameLog.h"

namespace se::vkgl {

Buffer* Buf(GLuint name) {
    if (Buffer** at = IndexSlot(g->bufIndex, name, false); at && *at) return *at;
    auto it = g->buffers.find(name);
    if (it == g->buffers.end()) return nullptr;
    if (Buffer** at = IndexSlot(g->bufIndex, name, true)) *at = it->second.get();
    return it->second.get();
}

namespace {
constexpr VkBufferUsageFlags kBufUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT;

void ReleaseOwn(Buffer& b) {
    if (!b.own) return;
    VkBuffer      buf   = b.own;
    VmaAllocation alloc = b.ownAlloc;
    b.own               = VK_NULL_HANDLE;
    b.ownAlloc          = nullptr;
    DeferDelete([buf, alloc]() { MemoryGiven(alloc), vmaDestroyBuffer(g->vma, buf, alloc); });
}

bool MakeOwn(Buffer& b, VkDeviceSize size) {
    SE_FRAME_PART("vk: make buffer");
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = std::max<VkDeviceSize>(size, 16);
    bi.usage = kBufUsage | (g->conditional ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0u);
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    // The culling passes read these at random: in the system's memory they take many times as long. (Only an allocation of its
    // own is heard.)
    constexpr VkDeviceSize kLarge = 1u << 20;
    if (g->memoryPriority && bi.size >= kLarge) ac.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    ac.priority = 1.0f;
    if (vmaCreateBuffer(g->vma, &bi, &ac, &b.own, &b.ownAlloc, nullptr) != VK_SUCCESS) {
        SE_LOG_ERROR("[vkgl] buffer of {} bytes failed", size);
        return false;
    }
    b.track = {};
    MemoryTaken(b.ownAlloc, g_site, "small changing buffers");
    return true;
}

// Bytes into the device-local buffer, in command order.
void CopyIntoOwn(Buffer& b, VkDeviceSize offset, VkDeviceSize size, const void* data) {
    if (!size || !data) return;
    g_tally.uploaded += size, ++g_tally.copies;
    EndScope();
    g_waits.Write(b.track, Use::Copy);
    BeforeCopy();
    if (size <= 65536 && (offset % 4) == 0 && (size % 4) == 0) {
        vkCmdUpdateBuffer(Cmd(), b.own, offset, size, data);
    } else {
        Slice s = RingAlloc(size, 16);
        std::memcpy(s.ptr, data, size);
        VkBufferCopy bc{s.offset, offset, size};
        vkCmdCopyBuffer(Cmd(), s.buf, b.own, 1, &bc);
    }
    AfterCopy();
}

// Ring-backed contents in a new slice of this frame.
void Rename(Buffer& b, int cause) {
    Slice s = RingAlloc(std::max<VkDeviceSize>(b.size, 16), 256);
    if (!b.shadow.empty()) std::memcpy(s.ptr, b.shadow.data(), b.shadow.size());
    g_tally.uploaded += b.shadow.size();
    ++g->statRenames[cause];
    g->statRenameBytes[cause] += b.shadow.size();
    b.cur            = s;
    b.ringFrame      = g->frameSerial;
    b.usedSinceWrite = false;
}
}  // namespace

void BufferData(Buffer& b, GLsizeiptr size, const void* data, GLenum usage) {
    b.size       = static_cast<VkDeviceSize>(std::max<GLsizeiptr>(size, 0));
    b.writeFrame = g->frameSerial;
    b.promoted   = false;
    const bool dynamic = usage == GL_STREAM_DRAW || usage == GL_DYNAMIC_DRAW || usage == GL_STREAM_READ ||
                         usage == GL_DYNAMIC_READ || usage == GL_STREAM_COPY || usage == GL_DYNAMIC_COPY;
    if (dynamic && !b.gpuWritten && b.size <= (16ull << 20)) {
        ReleaseOwn(b);
        b.inRing = true;
        b.shadow.assign(b.size, 0);
        if (data) std::memcpy(b.shadow.data(), data, b.size);
        Rename(b, 0);
        return;
    }
    b.inRing = false;
    b.shadow.clear();
    b.shadow.shrink_to_fit();
    ReleaseOwn(b);
    if (!MakeOwn(b, b.size)) return;
    b.cur            = {b.own, 0, nullptr};
    b.usedSinceWrite = false;
    if (data) CopyIntoOwn(b, 0, b.size, data);
}

void BufferSubData(Buffer& b, GLintptr offset, GLsizeiptr size, const void* data) {
    if (!data || size <= 0 || static_cast<VkDeviceSize>(offset + size) > b.size) return;
    b.writeFrame = g->frameSerial;
    if (b.promoted) {  // written again: back to the ring; the device copy goes once the GPU is done with it
        std::memcpy(b.shadow.data() + offset, data, size);
        ReleaseOwn(b);
        b.promoted = false;
        b.inRing   = true;
        ++g->statDemoted;
        Rename(b, 1);
        return;
    }
    if (b.inRing) {
        std::memcpy(b.shadow.data() + offset, data, size);
        if (b.ringFrame == g->frameSerial && !b.usedSinceWrite) std::memcpy(b.cur.ptr + offset, data, size);
        else Rename(b, 1);
        return;
    }
    if (b.own) CopyIntoOwn(b, offset, size, data);
}

void UseBuffer(Buffer& b) {
    if (b.inRing && b.ringFrame != g->frameSerial) {
        Rename(b, 2);  // last frame's slice goes back to the ring
        if (!b.promoteQueued && g->frameSerial - b.writeFrame >= 3) {
            b.promoteQueued = true;
            g->promoteQueue.push_back(&b);
        }
    }
    b.usedSinceWrite = true;
}

void PromoteStableBuffers() {
    for (Buffer* b : g->promoteQueue) {
        b->promoteQueued = false;
        if (!b->inRing || b->gpuWritten || g->frameSerial - b->writeFrame < 3) continue;
        if (!MakeOwn(*b, b->size)) continue;
        CopyIntoOwn(*b, 0, b->shadow.size(), b->shadow.data());
        b->inRing         = false;
        b->promoted       = true;
        b->cur            = {b->own, 0, nullptr};
        b->usedSinceWrite = false;
        ++g->statPromoted;
    }
    g->promoteQueue.clear();
}

// A ring-backed buffer a shader may write: moved into device-local memory first (outside a scope).
void PinForWrite(Buffer& b) {
    b.gpuWritten = true;
    if (b.promoted) {  // already in device memory; the GPU's writes make the CPU copy stale
        b.promoted = false;
        b.shadow.clear();
        b.shadow.shrink_to_fit();
        return;
    }
    if (!b.inRing) return;
    b.inRing = false;
    if (!MakeOwn(b, b.size)) return;
    std::vector<uint8_t> bytes = std::move(b.shadow);
    b.shadow.clear();
    b.cur = {b.own, 0, nullptr};
    CopyIntoOwn(b, 0, bytes.size(), bytes.data());
}

void DestroyBuffer(GLuint name) {
    auto it = g->buffers.find(name);
    if (it == g->buffers.end()) return;
    if (it->second->promoteQueued) std::erase(g->promoteQueue, it->second.get());
    ReleaseOwn(*it->second);
    if (Buffer** at = IndexSlot(g->bufIndex, name, false)) *at = nullptr;
    g->buffers.erase(it);
    ++g->bufferEpoch;
}

namespace {

struct HostCopy {
    VkBuffer      buf    = VK_NULL_HANDLE;
    VmaAllocation alloc  = nullptr;
    const void*   mapped = nullptr;
};

// The buffer copied, by the commands of this frame, to where the CPU will read it.
HostCopy CopyToHost(Buffer& b, VkDeviceSize offset, VkDeviceSize size) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    HostCopy          out;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(g->vma, &bi, &ac, &out.buf, &out.alloc, &info) != VK_SUCCESS) return {};
    out.mapped = info.pMappedData;
    EndScope();
    if (b.own) g_waits.Read(b.track, Use::Copy);
    BeforeCopy();
    VkBufferCopy region{};
    region.srcOffset = b.cur.offset + offset;
    region.size      = size;
    vkCmdCopyBuffer(Cmd(), b.cur.buf, out.buf, 1, &region);
    AfterCopy();
    return out;
}

}  // namespace

void ReadBuffer(Buffer& b, GLintptr offset, GLsizeiptr size, void* dst) {
    SE_FRAME_SCOPE("wait: buffer read back");
    if (!b.cur.buf || size <= 0 || !dst) return;
    const HostCopy copy = CopyToHost(b, static_cast<VkDeviceSize>(offset), static_cast<VkDeviceSize>(size));
    if (!copy.buf) return;
    Flush(true);
    vmaInvalidateAllocation(g->vma, copy.alloc, 0, VK_WHOLE_SIZE);
    std::memcpy(dst, copy.mapped, static_cast<size_t>(size));
    DeferDelete([copy]() { vmaDestroyBuffer(g->vma, copy.buf, copy.alloc); });
}

// (What a frame defers runs once its fence has been passed: the copy is done by then.)
void ReadBufferLater(Buffer& b, const std::shared_ptr<Arrival>& out) {
    if (!b.cur.buf || out->bytes.empty()) return;
    const HostCopy copy = CopyToHost(b, 0, out->bytes.size());
    if (!copy.buf) return;
    DeferDelete([copy, out]() {
        vmaInvalidateAllocation(g->vma, copy.alloc, 0, VK_WHOLE_SIZE);
        std::memcpy(out->bytes.data(), copy.mapped, out->bytes.size());
        out->there.store(true, std::memory_order_release);
        vmaDestroyBuffer(g->vma, copy.buf, copy.alloc);
    });
}

}  // namespace se::vkgl
#endif
