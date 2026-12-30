// The share of a level's blocks that has its turn: at least uShareLeast of them, fewer when the last turn's count says that they
// would be over uBudget. Powers of two, and no way back before half the budget is free, so that turns stay even.
layout(std430, binding = 7) buffer VoxT { uvec4 tally[]; };  // what a list held, and the share it was of
uniform int uTally, uTallyWas, uBudget, uHurryBudget;
// Of what a change reaches (tally z, w): all of it, or one in as many as the budget asks for.
int hurryShare(int least) {
    uvec4 was   = tally[uTallyWas];
    uint  all1  = was.z * max(was.w, 1u);
    int   share = least;
    while (share < 64 && all1 > uint(uHurryBudget) * uint(share)) share *= 2;
    if (gl_GlobalInvocationID == uvec3(0)) tally[uTally].w = uint(share);
    return share;
}
int shareOf(int least) {
    uvec4 was   = tally[uTallyWas];
    uint  all1  = was.x * max(was.y, 1u);
    int   share = least;
    while (share < 64 && all1 > uint(uBudget) * uint(share)) share *= 2;
    if (int(was.y) == 2 * share && all1 * 2u > uint(uBudget) * uint(share)) share *= 2;
    if (gl_GlobalInvocationID == uvec3(0)) tally[uTally].y = uint(share);
    return share;
}
