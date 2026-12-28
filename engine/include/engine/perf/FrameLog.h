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
 * Off, a scope is one read of a flag.
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace se::perf {

class FrameLog {
public:
    struct Options {
        std::string file;
        bool        slowOnly = false;
        float       slowMs   = 20.0f;  // slow: longer than this and than 1.5 times the usual frame
    };

    static FrameLog& Get();
    static bool      On() { return on_.load(std::memory_order_relaxed); }
    static int64_t   Now() { return Nanoseconds(std::chrono::steady_clock::now()); }
    static int64_t   Nanoseconds(std::chrono::steady_clock::time_point at) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
    }

    bool Start(const Options& options);
    void Stop();  // what is held is written

    void     NextFrame();  // the main loop's turn begins
    uint32_t Frame() const { return frame_.load(std::memory_order_relaxed); }

    // Names are literals: kept by pointer.
    void Cpu(const char* name, int64_t from, int64_t to);
    void CpuOf(uint32_t frame, const char* name, int64_t from, int64_t to);  // a wait for something of that frame
    void Gpu(uint32_t frame, const char* pass, double ms);
    void GpuFrame(uint32_t frame, double ms);  // the whole of it, passes and all
    void Count(const char* name, double value);
    void NameThread(const char* name);  // the calling one

    class Scope {
    public:
        explicit Scope(const char* name) : name_(On() ? name : nullptr), from_(name_ ? Now() : 0) {}
        ~Scope() {
            if (name_) Get().Cpu(name_, from_, Now());
        }
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        const char* name_;
        int64_t     from_;
    };

private:
    FrameLog();
    ~FrameLog();
    struct Impl;
    std::unique_ptr<Impl>           impl_;
    std::atomic<uint32_t>           frame_{0};
    inline static std::atomic<bool> on_{false};
};

}  // namespace se::perf

#define SE_FRAME_CONCAT_(a, b) a##b
#define SE_FRAME_CONCAT(a, b)  SE_FRAME_CONCAT_(a, b)
#define SE_FRAME_SCOPE(name)   ::se::perf::FrameLog::Scope SE_FRAME_CONCAT(seFrameScope_, __LINE__)(name)
