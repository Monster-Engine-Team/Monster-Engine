#pragma once
/**
 * Jobs - the engine's pool of worker threads for loading work: decoding images, building mesh
 * levels. One thread fewer than the machine has (the thread that waits for them keeps one).
 *
 * A job must not wait for another job of the pool (a pool full of waiters waits forever).
 */
#include "engine/core/ThreadPool.h"

namespace se {

ThreadPool& LoadJobs();

}  // namespace se
