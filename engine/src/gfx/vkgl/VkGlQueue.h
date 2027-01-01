#pragma once
// The GL calls carried out on a thread of their own (SE_VK_THREAD=0: where they are made). The
// thread that makes them writes each one, with what it points at copied, into a ring; the worker
// runs them in order. One writer, one reader. A call that gives something back waits for the ring to
// be empty (Drain) and then runs where it was made: the worker has nothing to do meanwhile, so the
// backend's objects are never touched by two threads at once.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>

namespace se::vkgl {

class CommandQueue {
public:
    using Run = void (*)(void* args);

    static constexpr size_t MaxPayload() { return kRing / 4 - kHead; }
    bool On() const { return on_; }
    void Start();
    void Stop();  // after everything written has run
    // Room for a call's arguments, written before the next Push, Kick or Drain. Null: too large for
    // the ring (Drain, and make the call directly).
    void* Push(Run run, size_t bytes) {
        const size_t size = (bytes + kHead + 15) & ~size_t{15};
        if (size > kRing / 4) return nullptr;
        if (++unpublished_ >= 32) Kick();
        const size_t at = static_cast<size_t>(head_ % kRing), left = kRing - at;
        if (size > left) {  // (a command is never split)
            WaitRoom(left + size);
            Write(nullptr, left);
        } else {
            WaitRoom(size);
        }
        return Write(run, size);
    }
    void Kick();   // what is written may run
    void Drain();  // ... and has run

private:
    static constexpr size_t kRing = size_t{32} << 20, kHead = 16;
    struct Head {
        Run      run;
        uint64_t size;
    };
    void* Write(Run run, size_t size) {
        uint8_t* p                  = ring_.get() + head_ % kRing;
        *reinterpret_cast<Head*>(p) = {run, size};
        head_ += size;
        return p + kHead;
    }
    void WaitRoom(size_t size);
    void Work();

    std::unique_ptr<uint8_t[]>        ring_;
    std::thread                       worker_;
    bool                              on_          = false;
    uint64_t                          head_        = 0;  // the writer's
    int                               unpublished_ = 0;
    alignas(64) std::atomic<uint64_t> published_{0};
    std::atomic<bool>                 asleep_{false};
    alignas(64) std::atomic<uint64_t> done_{0};
    bool                              stop_ = false;  // the worker's
};

}  // namespace se::vkgl
