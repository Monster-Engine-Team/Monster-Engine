// The air's light volume (gi::AirLight): how its cells lie before the eye. A cell is a tile of the screen by a
// slice of depth; slices thicken away from the eye, thin enough near it and starting at the eye itself:
// depth(s) = first * (exp(s * growth) - 1), s from 0 at the eye to 1 at the far end.
#ifndef AIR_VOLUME_GRID_GLSL
#define AIR_VOLUME_GRID_GLSL

uniform vec3 uAirSlices;  // first (m), growth, the far end (m)

float airSliceOf(float depth) { return log(max(depth, 0.0) / uAirSlices.x + 1.0) / uAirSlices.y; }
float airDepthOf(float slice) { return uAirSlices.x * (exp(slice * uAirSlices.y) - 1.0); }

#endif
