#pragma once
// A photographic lens as its surfaces, and the ghosts light leaves in it, by first-order optics: ray transfer matrices, which
// Lee and Eisemann 2013 proposed for flares. A ray is its height and its slope, in millimetres. Worked out once per lens.

#include <array>
#include <glm.hpp>
#include <vector>

namespace se {

struct LensSurface {
    float radius;    // positive: its centre lies behind it, towards the sensor. 0: the iris
    float gap;       // to the next surface
    float index;     // of what follows it
    float halfWidth;  // how far out it is clear
};

// height' = heightOfHeight x height + heightOfSlope x slope, and the slope alike.
struct RayMatrix {
    double hh = 1.0, hs = 0.0, sh = 0.0, ss = 1.0;
};
RayMatrix Then(const RayMatrix& next, const RayMatrix& before);

struct LensGhost {
    int   first = 0, second = 0;  // the surfaces that mirror: `second` turns the light back, `first` turns it on again
    float onSensor[2] = {};       // the sensor's height from the height and slope at the front surface
    // What it must pass, from the same two: the opening's height for them, and its half width. [0] bounds it closest.
    struct Opening {
        float fromHeight = 0.0f, fromSlope = 0.0f, halfWidth = 0.0f;
        bool  iris = false;
    };
    std::array<Opening, 4> openings{};
    int                    openingCount = 0;
    glm::vec3              passed{0.0f};  // share of the light left after both mirrors, red, green, blue
};

class LensSystem {
public:
    // US patent 2,673,491 (Tronnier 1954), a double Gauss of f/2, as printed in Smith, "Modern Lens Design", p. 312, for 50 mm.
    // iris: how far it is open, 1: f/2, 0.5: f/4.
    static LensSystem DoubleGauss(float iris = 1.0f);
    explicit LensSystem(std::vector<LensSurface> surfaces);

    float FocalLength() const { return focal_; }
    float SensorDistance() const { return sensor_; }  // behind the last surface, focused far away
    float PupilHalfWidth() const { return pupil_; }   // of the bundle that fills the iris, at the front
    const std::vector<LensSurface>& Surfaces() const { return surfaces_; }

    // Every pair of surfaces that mirror, those that light most of a sensor of this half diagonal first; `most` of them.
    std::vector<LensGhost> Ghosts(float sensorHalfDiagonal, int most) const;
    LensGhost              Ghost(int first, int second) const;

private:
    RayMatrix Bend(int surface, bool onwards) const;
    RayMatrix Mirror(int surface, bool onwards) const;
    RayMatrix Gap(int surface) const;  // from it to the next
    float     IndexBefore(int surface) const { return surface > 0 ? surfaces_[static_cast<size_t>(surface) - 1].index : 1.0f; }
    glm::vec3 MirroredShare(int surface) const;

    std::vector<LensSurface> surfaces_;
    float                    focal_ = 0.0f, sensor_ = 0.0f, pupil_ = 0.0f;
};

}  // namespace se
