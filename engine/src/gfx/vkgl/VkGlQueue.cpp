#if SE_HAS_VULKAN
#include "VkGlQueue.h"

#include "engine/perf/FrameLog.h"

#include <immintrin.h>

namespace se::vkgl {

namespace {
// Waits a little without giving the core away, then lets others run.
struct Spin {
    int  n = 0;
    void Once() {
        if (++n < 4000) _mm_pause();
        else std::this_thread::yield();
    }
};
}  // namespace

void CommandQueue::Start() {
    if (on_) return;
    ring_   = std::make_unique<uint8_t[]>(kRing);
    stop_   = false;
    on_     = true;
    worker_ = std::thread([this] { Work(); });
}

void CommandQueue::Stop() {
    if (!on_) return;
    *static_cast<CommandQueue**>(Push([](void* a) { (*static_cast<CommandQueue**>(a))->stop_ = true; }, sizeof(CommandQueue*))) = this;
    Kick();
    worker_.join();
    on_ = false;
}

void CommandQueue::Kick() {
    unpublished_ = 0;
    published_.store(head_, std::memory_order_seq_cst);
    if (asleep_.load(std::memory_order_seq_cst)) published_.notify_one();
}

void CommandQueue::Drain() {
    if (done_.load(std::memory_order_acquire) == head_) return;
    Kick();
    for (Spin s; done_.load(std::memory_order_acquire) != head_;) s.Once();
}

void CommandQueue::WaitRoom(size_t size) {
    if (head_ + size - done_.load(std::memory_order_acquire) <= kRing) return;
    Kick();
    SE_FRAME_SCOPE("vk: wait for room in the queue");
    for (Spin s; head_ + size - done_.load(std::memory_order_acquire) > kRing;) s.Once();
}

void CommandQueue::Work() {
    perf::FrameLog::Get().NameThread("vulkan");
    uint64_t at = done_.load(std::memory_order_relaxed);
    while (!stop_) {
        uint64_t end = published_.load(std::memory_order_acquire);
        for (int i = 0; i < 4000 && end == at; ++i) {
            _mm_pause();
            end = published_.load(std::memory_order_acquire);
        }
        if (end == at) {
            asleep_.store(true, std::memory_order_seq_cst);
            if (published_.load(std::memory_order_seq_cst) == at) {
                SE_FRAME_SCOPE("vk: nothing to do");
                published_.wait(at, std::memory_order_seq_cst);
            }
            asleep_.store(false, std::memory_order_seq_cst);
            continue;
        }
        while (at != end) {
            uint8_t*   p = ring_.get() + at % kRing;
            const Head h = *reinterpret_cast<Head*>(p);
            if (h.run) h.run(p + kHead);
            at += h.size;
            done_.store(at, std::memory_order_release);
        }
    }
}

}  // namespace se::vkgl
#endif
