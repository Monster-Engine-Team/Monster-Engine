// Which points are traced this frame.
layout(std430, binding = 14) buffer AirJobs {
    uint groups[3];            // of the trace's indirect dispatch
    uint listed;               // jobs asked for, more than fit among them
    uint asked, unlit;         // points asked for this frame, and of them those without light yet
    uint lastAsked, lastFresh; // the same of the last frame
    uint jobs[];               // records
};
uniform int uAirBudget;  // points a frame in the long run; twice as many fit
