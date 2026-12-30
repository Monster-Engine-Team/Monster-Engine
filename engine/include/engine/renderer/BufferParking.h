#pragma once
/**
 * BufferParking.h - Vertices and indices nothing draws, out of GPU memory.
 *
 * A mesh made cluster geometry (AutoClusters.h) is drawn from the ClusterRenderer's buffers, and its
 * coarser levels not at all; its own buffers are kept for the few cases that draw it as it was (a look
 * the clusters do not read, clusters turned off). Here their bytes go to the DiskCache, mapped, and the
 * GPU's copy is let go. VertexArray::Bind and GetId call them back, once: they then stay.
 *
 * SE_PARK_BUFFERS=0 turns it off. Nothing is parked where the DiskCache is off.
 */
#include <cstdint>
#include <future>
#include <memory>
#include <vector>

#include "engine/core/DiskCache.h"

namespace se {

class IndexBuffer;
class ThreadPool;
class VertexBuffer;

// Where the bytes of one buffer are while the GPU does not have them.
class ParkedBytes {
   public:
    bool Parked() const { return blob_ != nullptr; }
    bool CameBack() const { return cameBack_; }
    void Park(uint32_t buffer, CacheBlob bytes);
    void CallBack(uint32_t buffer);

   private:
    std::unique_ptr<CacheBlob> blob_;
    bool                       cameBack_ = false;
};

class BufferParking {
   public:
    struct Totals {
        uint32_t parked = 0, cameBack = 0;  // buffers
        uint64_t bytes  = 0;                // of those parked now
    };

    static bool Enabled();  // SE_PARK_BUFFERS
    // To be parked: takes the buffer's CPU copy (which is let go in any case). From any thread.
    static void   Add(const std::shared_ptr<VertexBuffer>& buffer);
    static void   Add(const std::shared_ptr<IndexBuffer>& buffer);
    static Totals Now();

    // Once a frame, before anything is drawn: what was added starts on its way to the disk, and what
    // got there leaves the GPU. `all`: waits for all of it (tests).
    void Update(ThreadPool& pool, bool all = false);

   private:
    struct Leaving {
        std::weak_ptr<VertexBuffer> vertices;  // one of the two
        std::weak_ptr<IndexBuffer>  indices;
        std::future<CacheBlob>      bytes;
    };
    std::vector<Leaving> leaving_;
};

}  // namespace se
