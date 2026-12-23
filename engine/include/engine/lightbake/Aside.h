#pragma once
/**
 * Aside - A bake beside a program that goes on. While one of these lives, what its thread bakes gives up
 * soon after `stop` turns true (BakeReport::failed says so), and works on threads that let the program's
 * go first. The graphics card does its part in steps of 20 ms, on a queue of low priority, with or without it.
 */
#include <atomic>

namespace se::bake {

class Aside {
   public:
    explicit Aside(const std::atomic<bool>& stop);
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
    int                      priority_;
};

}  // namespace se::bake
