#ifndef DUST_GLSL
#define DUST_GLSL
// The specks of dust (dust.vert, dust.frag; VolumetricPass::DrawDust has the first two as well).
const float kDustCell    = 0.12;  // m: one speck at most in each cell
const float kDustReach   = 3.5;   // m: the specks further than this are too small to see
const float kDustNearest = 0.3;   // m from the eye
#endif
