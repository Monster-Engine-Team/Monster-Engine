#ifndef FRAGMENT_PLACE_GLSL
#define FRAGMENT_PLACE_GLSL
// Where the point being lit is. For a surface drawn now, its own fragment says; for one read back from the
// G-buffer (model.frag's SE_RESOLVE) the pixels beside it may be of other surfaces: what was kept says.
#ifdef SE_RESOLVE
float seAhead;  // m in front of the eye
#define SE_AHEAD seAhead
#define SE_FACE(p) v_Normal
#else
#define SE_AHEAD (1.0 / gl_FragCoord.w)
#define SE_FACE(p) normalize(cross(dFdx(p), dFdy(p)))
#endif
#endif
