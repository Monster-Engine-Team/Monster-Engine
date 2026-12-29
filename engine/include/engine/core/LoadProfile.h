#pragma once
/**
 * LoadProfile - where the time of a load goes, stage by stage.
 *
 * A piece of loading work is timed with SE_LOAD_SCOPE("stage"): its wall time is added to that
 * stage's total, from any thread (the totals of work done on several threads at once add up to
 * more than the wall time it took). Report prints the stages, slowest first, one line each:
 *
 *   ## load: <stage> <milliseconds> ms <times>x
 *
 * and empties the totals, so the next load is counted on its own. Stages nest freely (an image's
 * decode inside a texture's load): each is its own total.
 */
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/perf/FrameLog.h"

namespace se {

class LoadProfile {
   public:
    struct Stage {
        std::string name;
        double      ms    = 0.0;
        int         count = 0;
    };

    static void   Add(const char* stage, double ms);
    static double Total(const char* stage);  // ms so far (0: never)
    static int    Count(const char* stage);
    static std::vector<Stage> Stages();      // slowest first
    static void   Report(std::FILE* out = stdout, const char* prefix = "## load:");
    static void   Reset();

    class Scope {
       public:
        explicit Scope(const char* stage) : logged_(stage), stage_(stage), start_(std::chrono::steady_clock::now()) {}
        ~Scope() { Add(stage_, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count()); }
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;

       private:
        perf::FrameLog::Scope                 logged_;  // (a load during play is seen in its frame)
        const char*                           stage_;
        std::chrono::steady_clock::time_point start_;
    };
};

}  // namespace se

#define SE_LOAD_CONCAT_(a, b) a##b
#define SE_LOAD_CONCAT(a, b)  SE_LOAD_CONCAT_(a, b)
#define SE_LOAD_SCOPE(stage)  ::se::LoadProfile::Scope SE_LOAD_CONCAT(seLoadScope_, __LINE__)(stage)
