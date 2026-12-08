#pragma once
/**
 * AcousticField - the acoustics of a level worked out once (a bake) and read while playing.
 *
 * Probes stand on every floor one can walk on, an ear's height over it. From each, rays go out in
 * every direction and bounce off what they meet (losing to each surface what its material takes
 * in, by band, and to the air on the way); every bounce sends some of its sound back to the probe
 * (a "diffuse rain": a ray from the bounce to the probe, if nothing is between). What comes back,
 * and when, is the probe's echo: how long it rings in each band (T60), how loud its early
 * reflections and its late reverberation are, where each comes from, how much of the sky it sees.
 * The probes that see each other are linked: the shortest way over them is the way a sound goes
 * round corners and through doors.
 *
 * The geometry is the program's own: it gives a ray caster (RayFn), with the material of what each
 * ray meets (an index into se::acoustics::Materials()).
 */

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <glm.hpp>

#include "engine/audio/Acoustics.h"
#include "engine/audio/AudioSystem.h"

namespace se::acoustics {

struct Hit {
    float     distance = 0.0f;
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    int       material = 0;   // into Materials()
    int       body     = -1;  // what was hit (the caster's own id), to look past it
};
// From `from` along the unit `dir`, at most `maxDist`, not seeing `ignore` (-1: nothing ignored).
// False: nothing in the way. Called from several threads at once while baking.
using RayFn = std::function<bool(const glm::vec3& from, const glm::vec3& dir, float maxDist, int ignore, Hit& hit)>;

struct BakeSettings {
    glm::vec3 min{-50.0f}, max{50.0f};  // the box probes are looked for in
    float     spacing     = 3.0f;       // m between probes, on the floor
    float     height      = 1.6f;       // m over the floor
    int       rays        = 768;        // from each probe
    // Bounces followed; what a ray still carries after them goes on ringing as a room of its size
    // and absorption does (added to the late sound, from the probe's own decay).
    int       bounces     = 32;
    float     reach       = 150.0f;  // m: a ray that meets nothing this far is gone (the sky)
    float     duration    = 2.5f;    // s of echo followed
    float     linkRange   = 30.0f;   // m: probes this near are tried for seeing each other
    int       maxLinks    = 24;      // the nearest that see each other, each probe
    int       maxProbes   = 20000;
    glm::vec3 focus{0.0f};              // more probes than maxProbes: those nearest this (x, z) are kept
    int       threads     = 0;  // 0: all the processor has
    uint32_t  seed        = 1;
};

struct Probe {
    glm::vec3 pos{0.0f};
    Bands     t60{0.1f, 0.1f, 0.1f};  // s for the late sound to fall 60 dB, by band
    Bands     early{0.0f, 0.0f, 0.0f};  // energy of the reflections in the first 80 ms, against the direct sound 1 m off
    Bands     late{0.0f, 0.0f, 0.0f};   // ... after 80 ms
    glm::vec3 earlyDir{0.0f};  // where the early reflections come from (world; length 0 all round .. 1 one way)
    glm::vec3 lateDir{0.0f};
    float     open       = 0.0f;  // share of the ways from the horizon up that meet nothing within 40 m (sky, a field)
    float     firstDelay = 0.0f;  // s to the first reflection
    float     meanFree   = 0.0f;  // m, mean way between bounces
    float     echoDelay  = 0.0f;  // s: a distinct echo in the open (the mirror image of a wall met square on, 50 ms or more back: a facade, a cliff), 0 none
    float     echoLevel  = 0.0f;  // its energy against the direct sound 1 m off
    uint32_t  firstLink  = 0, links = 0;  // into Field::Links()
};

struct Link {
    uint32_t to       = 0;
    float    distance = 0.0f;
};

class Field {
   public:
    // The bake. `report`: one line of what was made, and how long it took.
    static Field Bake(const RayFn& ray, const BakeSettings& settings, std::string* report = nullptr);
    // `key`: what the bake was made from (the geometry, the settings); a file for another key is
    // not loaded.
    bool Save(const std::string& path, uint64_t key) const;
    bool Load(const std::string& path, uint64_t key);

    bool                      Empty() const { return probes_.empty(); }
    const std::vector<Probe>& Probes() const { return probes_; }
    const std::vector<Link>&  Links() const { return links_; }
    const BakeSettings&       Settings() const { return settings_; }

    struct Near {
        int   probe  = -1;
        float weight = 0.0f;
    };
    // The probes round `at` that it sees, the nearest `k` (weights by inverse square distance, adding
    // to 1). None seen: the nearest one alone.
    std::vector<Near> Around(const glm::vec3& at, const RayFn& ray, int k = 4) const;
    // The acoustics at `at`, from the probes round it. (An empty field: the open air.)
    Probe At(const glm::vec3& at, const RayFn& ray) const;

    // The shortest way a sound goes from `from` to `to` over probes that see each other, pulled
    // tight round the corners (a ray says what can be skipped). Not found: no way within `maxLength`.
    struct Route {
        bool                   found  = false;
        float                  length = 0.0f;
        std::vector<glm::vec3> points;  // `from`, the corners, `to`
    };
    Route Way(const glm::vec3& from, const glm::vec3& to, const RayFn& ray, float maxLength = 120.0f) const;

    // What reaches each probe of a sound made at `source` (energy by band, against the sound 1 m
    // off): straight to a probe that sees it; round the edges to the others, by the shortest way
    // over probes that see each other, any angle (a probe that the way's last corner sees is
    // reached from that corner: Theta*), less what Maekawa's screen takes for the way's extra
    // length; plus what comes through what is between (Through). The air takes its share of each.
    // A probe no way reaches within `maxLength`, and that nothing comes through to: nothing.
    struct Arrival {
        Bands energy{0.0f, 0.0f, 0.0f};
        Bands round{0.0f, 0.0f, 0.0f};    // ... of it, the way round (or straight)
        Bands through{0.0f, 0.0f, 0.0f};  // ... of it, through walls
        float length  = 0.0f;   // m of the way round (the straight distance, seen)
        float extra   = 0.0f;   // m it is longer than the straight line
        bool  seen    = false;  // the probe sees the source
        bool  reached = false;  // a way round was found
    };
    std::vector<Arrival> Spread(const glm::vec3& source, const RayFn& ray, float maxLength = 120.0f) const;

   private:
    std::vector<Probe> probes_;
    std::vector<Link>  links_;
    BakeSettings       settings_;
    // A grid of the probes in x and z, for finding the nearest.
    float                              cell_ = 3.0f;
    glm::ivec2                         gridMin_{0}, gridSize_{0};
    std::vector<std::vector<uint32_t>> grid_;
    void                               Index();
    std::vector<uint32_t>              Nearest(const glm::vec3& at, int k, float within) const;
};

// The listener's reverberation from the acoustics where they are, for se::AudioSystem::SetReverb.
// `forward` and `up`: the listener's, to turn where the reflections come from into their frame.
ReverbDesc ReverbFor(const Probe& here, const glm::vec3& forward, const glm::vec3& up);

// The transmission through what is between `from` and `to` (each thing met counted once: a wall),
// by band; `crossed`: how many things.
Bands Through(const glm::vec3& from, const glm::vec3& to, const RayFn& ray, int* crossed = nullptr, int most = 4);

}  // namespace se::acoustics
