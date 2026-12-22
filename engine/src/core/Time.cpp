#include "engine/core/Time.h"

namespace se {

float    Time::s_deltaTime      = 0.0f;
float    Time::s_time           = 0.0f;
float    Time::s_unscaledTime   = 0.0f;
float    Time::s_fixedDeltaTime = 1.0f / 60.0f;
float    Time::s_timeScale      = 1.0f;
uint64_t Time::s_frameCount     = 0;

void Time::Update(float rawDeltaTime) {
    s_deltaTime = rawDeltaTime;
    s_unscaledTime += rawDeltaTime;
    s_time += rawDeltaTime * s_timeScale;
    ++s_frameCount;
}

} // namespace se
