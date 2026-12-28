// The cells of the air's volume, for the passes that go over them.
#include "../include/air_volume_grid.glsl"

uniform ivec3     uAirCells;
uniform mat4      uAirInvViewProj;
uniform vec3      uAirAxis;    // the way the eye looks
uniform vec2      uAirScreen;  // pixels
uniform sampler2D uAirDeep;    // what each tile shows (air_deep.comp, air_widen.comp)

const int   kCorners    = 16;    // points a cell is blended from: eight of a grid, and of the next one where the two meet
const float kBeforeWall = 0.05;  // m a place is kept in front of what the tile shows: its light is the near side's

// The place of a cell's middle, in the air that is seen: before what stands in the tile's middle or, for the cells past
// that, on the way to the farthest thing the tile shows (its middle's ray would be behind the wall there). False: nothing
// seen reads the cell (a reader blends the cells beside its own: one tile and one slice more than what is seen).
bool airCellPlace(ivec3 cell, out vec3 p) {
    vec4 seen = texelFetch(uAirDeep, cell.xy, 0);  // farthest, that of the tiles round it too, middle, farthest pixel
    p         = uAirEye;
    if (airDepthOf((float(cell.z) - 0.5) / float(uAirCells.z)) > seen.y) return false;
    float depth = airDepthOf((float(cell.z) + 0.5) / float(uAirCells.z));
    vec2  at    = (vec2(cell.xy) + 0.5) / vec2(uAirCells.xy);
    float wall  = seen.z;
    if (depth > wall - kBeforeWall) {
        int pixel = int(seen.w);
        at   = (vec2(pixel % 4096, pixel / 4096) + 0.5) / uAirScreen;
        wall = seen.x;
    }
    depth    = min(depth, max(wall - kBeforeWall, 0.5 * wall));
    vec4 far = uAirInvViewProj * vec4(at * 2.0 - 1.0, 1.0, 1.0);
    vec3 way = far.xyz / far.w - uAirEye;
    p        = uAirEye + way * (depth / max(dot(way, uAirAxis), 1e-6));
    return true;
}
