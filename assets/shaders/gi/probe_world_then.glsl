// What a ray told now and the last frame, where voxelsTell left out what moves: that is met here, where it is and where
// it was. was: what it told then and how far off that was (0: not known).
void moversTell(vec3 o, vec3 d, inout int src, inout vec3 light, inout float dist, inout int lv, out vec4 was) {
    was = src == 0 ? vec4(light, dist) : wasKnown ? vec4(lightWas, dist) : vec4(0.0);
    float then = voxMoverAt(o, d, 0.0, dist, true);
    int   i = voxMoved;
    if (i >= 0) { vec3 p = o + d * then; moverLight(i, p, voxMoverFacing(i, p, true)), was = vec4(lightWas, max(then, 1e-3)); }
    float now = voxMoverAt(o, d, 0.0, dist, false);
    i = voxMoved;
    if (i >= 0) voxAt = o + d * now, voxFaced = voxMoverFacing(i, voxAt, false), light = moverLight(i, voxAt, voxFaced), dist = now, src = 2, lv = -1, voxExact = false, voxMoved = i;
}
