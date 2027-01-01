#pragma once
/**
 * Aside - A bake beside a program that goes on. While one of these lives, what its thread bakes gives up
 * soon after `stop` turns true (BakeReport::failed says so), and works on threads that let the program's
 * go first. The graphics card does its part in steps of 20 ms, on a queue of low priority, with or without it.
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

namespace se::bake {

/** @brief Publishes one bake coordinator's progress to the loading UI at batch boundaries. */
class BakeProgress {
   public:
    /** @brief One coherent reading. Work and time refer only to the current batch. */
    struct Reading {
        std::string stage, task;
        size_t step = 0, steps = 0, batch = 0;
        uint64_t done = 0, total = 0;
        std::chrono::steady_clock::time_point since{};
    };
    Reading Read() const {
        const std::lock_guard lock(mutex_);
        return state_;
    }
    void Reset(const char* stage) {
        const std::lock_guard lock(mutex_);
        state_ = {};
        state_.stage = stage;
    }

   private:
    friend class Aside;
    mutable std::mutex mutex_;
    Reading state_;
};

/** @brief Scopes cancellation and optional progress to one bake, independent of other jobs. */
class Aside {
   public:
    explicit Aside(const std::atomic<bool>& stop, BakeProgress* progress = nullptr);
    static void Stage(const char* name, size_t step = 0, size_t steps = 0);
    static void Task(const char* name);
    static void Work(uint64_t done, uint64_t total);
    ~Aside();
    Aside(const Aside&)            = delete;
    Aside& operator=(const Aside&) = delete;

    // Of this thread. Null: none.
    static const std::atomic<bool>* Current();
    // Makes this thread one of those that work for a bake with that `stop`.
    static void Join(const std::atomic<bool>* stop);
    // Throws where this thread's bake should give up.
    static void Check();

   private:
    const std::atomic<bool>* before_;
    BakeProgress*            previousProgress_;
    int                      priority_;
};

}  // namespace se::bake
