#pragma once
/**
 * FrameLog - what every frame's time was spent on, frame by frame, in a file (tools/frame_log.py reads it).
 *
 * One clock for all threads: a scope on any thread, a wait and a frame's start are stretches of the same time line.
 * The GPU's passes come some frames late and carry the number of the frame they were drawn in.
 *
 *   SE_FRAME_LOG=<file>    every frame, from the start of the main loop
 *   Start({.file = ..., .slowOnly = true})   only the slow frames and those around them
 *
 * SE_FRAME_SCOPE is always logged. SE_FRAME_PART, for what lies deeper, only from kPartNs on, or every one with
 * Options::detail (SE_FRAME_DETAIL=1). Off, either is one read of a flag.
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "engine/core/Api.h"
#include "engine/perf/Heap.h"

namespace se::perf {

class FrameLog {
public:
    struct Options {
        std::string file;
        bool        slowOnly = false;
        bool        detail   = false;  // every SE_FRAME_PART, and what costs the GPU something to measure
        float       slowMs   = 20.0f;  // slow: longer than this and than 1.5 times the usual frame
    };

    static FrameLog& Get();
    static constexpr int64_t kPartNs = 100000;
    static bool      On() { return on_.load(std::memory_order_relaxed); }
    static bool      Detail() { return detail_.load(std::memory_order_relaxed); }
    static int64_t   Now() { return Nanoseconds(std::chrono::steady_clock::now()); }
    static int64_t   Nanoseconds(std::chrono::steady_clock::time_point at) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
    }

    bool Start(const Options& options);
    void Stop();  // what is held is written

    void     NextFrame();  // the main loop's turn begins
    uint32_t Frame() const { return frame_.load(std::memory_order_relaxed); }

    // Names are literals: kept by pointer. `which`: the number of the thing it was done for, if there are many.
    void Cpu(const char* name, int64_t from, int64_t to, int which = -1);
    void CpuOf(uint32_t frame, const char* name, int64_t from, int64_t to);  // a wait for something of that frame
    void Gpu(uint32_t frame, const char* pass, double ms);
    void GpuFrame(uint32_t frame, double ms);  // the whole of it, passes and all
    void Count(const char* name, double value);
    void CountOf(uint32_t frame, const std::string& owner, const char* name, double value);  // of a pass, or of who holds the memory
    void Note(const std::string& what, double value = 0.0);  // something that happened: a shader made, a level moved on
    // The calling one, before its first scope. Threads of one name are added up; one that ends leaves its lane to the next.
    void NameThread(const std::string& name);
    void LeaveLane(int lane);  // (a thread that ends calls it by itself)

    class Scope {
    public:
        explicit Scope(const char* name, int which = -1, int64_t least = 0)
            : name_(On() ? name : nullptr), which_(which), least_(least), from_(name_ ? Now() : 0) {
            if (name_ && Detail()) heapFrom_ = HeapUseOfThisThread();
        }
        ~Scope() {
            if (!name_) return;
            const int64_t to = Now();
            if (to - from_ >= least_ || Detail()) Get().Cpu(name_, from_, to, which_);
            if (Detail()) Get().HeapOf(name_, heapFrom_);
        }
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        const char* name_;
        int         which_;
        int64_t     least_, from_;
        HeapUse     heapFrom_;
    };

private:
    FrameLog();
    void HeapOf(const char* scope, const HeapUse& from);  // what the scope took through operator new, those inside it too
    void Memory(bool last);
    struct Impl;
    std::unique_ptr<Impl>           impl_;
    std::atomic<uint32_t>           frame_{0};
    SE_API static std::atomic<bool> on_, detail_;
};

}  // namespace se::perf

#define SE_FRAME_CONCAT_(a, b) a##b
#define SE_FRAME_CONCAT(a, b)  SE_FRAME_CONCAT_(a, b)
#define SE_FRAME_SCOPE(name)   ::se::perf::FrameLog::Scope SE_FRAME_CONCAT(seFrameScope_, __LINE__)(name)
// First in a job given to a thread that is not its own (std::async, a thread for one task).
#define SE_FRAME_JOB(name)                                      \
    ::se::perf::FrameLog::Get().NameThread("background");       \
    SE_FRAME_SCOPE(name)
#define SE_FRAME_PART(name)    ::se::perf::FrameLog::Scope SE_FRAME_CONCAT(seFrameScope_, __LINE__)(name, -1, ::se::perf::FrameLog::kPartNs)
#define SE_FRAME_PART_OF(name, which) \
    ::se::perf::FrameLog::Scope SE_FRAME_CONCAT(seFrameScope_, __LINE__)(name, which, ::se::perf::FrameLog::kPartNs)
