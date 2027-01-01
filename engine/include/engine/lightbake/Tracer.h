#pragma once
// The baker's path tracer: ray queries in compute shaders, on the graphics card.
//
// What the light does: a surface is matt and the same on both its sides, a face met from behind
// reflects and glows as from the front. Normals are the vertices' ones between the corners, turned to
// the side that is met, and nothing comes from below the face. Lamps and the sun only give light.
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "engine/lightbake/Light.h"
#include "engine/lightbake/Scene.h"

namespace se::bake {

struct TraceAsk {
    uint32_t paths    = 1024;   // for a range, spread evenly over its places
    uint32_t seed     = 0;      // another seed gives an independent answer
    uint32_t batches  = 16;     // independent runs the paths are split in: their spread is the error
    bool     straight = true;   // false leaves out what comes straight from lamps and the sun
    bool     sky      = true;   // false leaves out what comes straight from the sky
    bool     surfaces = true;   // false leaves out what comes from surfaces: their glow and what they send back
    bool     plain    = false;  // no rays sent to the sky or to glowing faces, no guiding: slow and simple
    float    enough   = 0.0f;   // over 0: a range stops once its light is known to this share, 95 % sure in each
                                // colour; `paths` is then the most it gets
    float dark = 0.0f;          // where the light is under this, the share is of this
    uint32_t bounces = 0;       // the most a path takes before it ends; 0: as many as chance gives it
    bool     recall  = false;   // paths end where Recall has the light
    uint32_t parts   = 1;       // a run is traced in this many at once, or few ranges leave most of the card idle.
                                // Of a single batch and without `enough`; it has to divide `paths`
};

struct Traced {
    Arriving  arriving;
    glm::vec3 error{0.0f};  // standard error of arriving.light
    uint32_t  paths = 0;    // spent
};

// How much of a lamp or of the sun a range sees, soft edges included: the light that gets there over
// the light its normals would get with nothing in the way, not even the surface's own flat faces. The
// lamp worked out with the normal alone, times this, is what arrives. 0 where nothing would.
struct Share {
    float share = 0.0f, error = 0.0f;
};
constexpr int kSun = -1;

// What stands around a place, over the half sphere above its face, each direction by its cosine.
struct Nearness {
    float perMetre = 0.0f;  // the mean of one over the distance, 0 for the sky. h under a ceiling: 2 / (3 h)
    float open     = 1.0f;  // the mean distance in metres, none counted over one
    float inside   = 0.0f;  // share of the rays that met the back of a face
};

// Light worked out before, of all that arrives. A path that ends on it needs no bounces of its own, and
// brings a mean over many paths in place of what one would find.
struct KnownLight {
    std::vector<glm::vec3> corners;  // three for each triangle, mesh after mesh: its place in the map and -1, or
                                     // the light itself. -2 for the third number: none known, the path goes on
    int                    width = 0, height = 0;
    std::vector<glm::vec4> texels;          // the fourth number 0: nothing to read there, the path goes on
    std::vector<glm::vec4> glowing;         // one for each triangle of the whole scene, mesh after mesh, or none at all.
                                            // Of one that glows and is in no map: the light on its front, and 1. Paths end
                                            // there too, and what it sends back goes with its glow. 0: the path goes on
    float                  nearest = 0.05f;  // metres: what is met closer than this is followed on, a map is too coarse for it
    float                  bright  = 3.0f;   // rays are sent to the texels with over this many times the mean light: a small
                                             // one that paths only meet by luck makes spots. 0: to none. Changes no mean
    bool mappedOnly = false;  // corners omit entire unmapped meshes, which never terminate a path on this map
};

// What a ray meets, for a picture: a surface shows its glow plus its albedo times the light at `place`.
struct Meeting {
    Place     place;
    glm::vec3 albedo{0.0f}, glow{0.0f};  // where it meets nothing: 0, and the sky's radiance
    bool      met = false;
};

// How far a point in the air sees, each way: a square of `tile` x `tile` directions folded onto it (an
// octahedral map, Octahedral below), each the mean distance and the mean of its square of 4 rays.
struct Sight {
    std::vector<glm::vec2> reach;            // tile * tile a point, the rows one after the other
    std::vector<float>     inside;           // a point: the share of all its rays that met the back of a face
    std::vector<float>     leaves;           // and of those that leave more shut things than they enter, where asked
};
glm::vec3 Octahedral(const glm::vec2& uv);  // the direction at a place of that square, 0 to 1 each way

class Tracer {
   public:
    // Keeps nothing of the scene. `checked` is for the tests: it runs with Vulkan's validation layers.
    // Throws std::runtime_error without a card that can, or when the card fails.
    explicit Tracer(const Scene& scene, bool checked = false);
    ~Tracer();

    // One answer for each range, in their order. Any number of ranges: they go in pieces.
    std::vector<Traced> Trace(std::span<const Place> places, std::span<const Range> ranges, const TraceAsk& ask = {});

    // For TraceAsk::recall. `drawn` is the scene this was made of with its meshes cut in pieces, Mesh::source
    // saying what each is a piece of, and `light` holds what is known of its triangles. Paths go on using the
    // scene that was not cut.
    void Recall(const Scene& drawn, const KnownLight& light);

    // `light`: a lamp's number in the scene, or kSun.
    std::vector<Share> Shares(std::span<const Place> places, std::span<const Range> ranges, int light, uint32_t rays = 256, uint32_t seed = 0);

    std::vector<Nearness> Near(std::span<const Place> places, uint32_t rays = 64, uint32_t seed = 0);

    // What each pixel's middle meets, rows from the top. `seen` is 0 where it meets nothing.
    std::vector<Place> Look(const Camera& camera, std::vector<uint8_t>& seen);

    // Every way round a point, laid out as the sky's map is (SkyDirection of each texel's middle).
    // Mirrors are followed, three at most.
    std::vector<Meeting> Around(const glm::vec3& from, int width, int height);

    // Distances up to `farthest`. Surfaces that rays may cross (Material::through) count as not there.
    Sight See(std::span<const glm::vec3> points, int tile, float farthest, bool things = false);

    struct Spent {
        uint64_t paths = 0, rays = 0;
        double   seconds = 0.0;  // on the card
    };
    Spent Spending() const;  // by Trace and Near, since the start

    int Complaints() const;  // of the validation layers

   private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}  // namespace se::bake
