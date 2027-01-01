#pragma once
// A scene as the bake sees it: triangles, materials, lamps, a sun and a sky.
// Metres, y up, faces counter-clockwise from outside. Light is linear and in radiometric units:
// radiance for what glows and for the sky, irradiance for the sun.
#include <cstdint>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se::bake {

using glm::vec2;
using glm::vec3;
using glm::vec4;

struct Texture {
    int               width = 0, height = 0;
    std::vector<vec4> texels;  // the first row is v = 0

    vec4 At(vec2 uv, bool clampV = false) const;  // bilinear, repeats
};

struct Material {
    std::string name;
    vec3        albedo{0.5f};
    vec3        glow{0.0f};
    int         texture = -1;     // multiplies the albedo
    bool        cutout  = false;  // nothing is there where the texture's alpha is under a half
    float       through = 0.0f;   // the share of the rays that cross it as if it were not there, each time one meets it
    bool        sheet   = false;  // it has no inside: whoever sees its back is not within something
    bool        mirror  = false;  // smooth metal: a picture of the surroundings (Surroundings.h) shows what it
                                  // mirrors, times its albedo. To the light it is matt as the rest
};

struct Mesh {
    std::string           name;
    int                   material = 0;
    bool                  smooth   = false;  // the normals are not those of the faces
    bool                  mapped   = true;   // false: it stands in the way and sends light back as any other, but
                                             // no light is worked out for it, and the BakedScene does not have it
    int                   source   = -1;     // the bake's own: which of the scene's meshes this is a part of
    std::vector<vec3>     position, normal;
    std::vector<vec2>     uv;
    std::vector<uint32_t> index;
};

// A sphere that glows. Rays do not meet it: it only gives light. The rest is what a program that draws its
// lamps by a formula of its own may do to their light, so that what bounces is what is drawn.
struct Lamp {
    vec3  at{0.0f};
    float radius = 0.05f;
    vec3  radiance{0.0f};
    // A spot: all of its light within the cone of cosine `inner` round `to`, none outside that of `outer`,
    // a smoothstep of the cosine between. `outer` under -1: every way.
    vec3  to{0.0f, -1.0f, 0.0f};
    float outer = -2.0f, inner = -2.0f;
    float range = 0.0f;  // metres: times (1 - (d / range)^4)^2, none from there on (Karis 2013). 0: no end
    float least = 0.0f;  // metres: no more light nearer than this than at this distance
    bool  pastGlow = false;  // what glows does not stop its light: the bulb, the tube or the shade drawn round it
};

struct Sun {
    vec3  to{0.0f, 1.0f, 0.0f};
    float radius = 0.00465f;    // radians: half of the 0.533 degrees seen from the ground
    vec3  irradiance{0.0f};     // on a surface that faces it
};

struct Camera {
    vec3  from{0.0f, 1.0f, 3.0f}, at{0.0f};
    float fov   = 60.0f;  // degrees, bottom to top
    int   width = 320, height = 180;
};

// A place whose light is known on paper: the irradiance over pi.
struct Known {
    std::string name;
    vec3        at, normal;
    vec3        light;
};

struct Scene {
    std::string           name;
    std::vector<Material> materials;
    std::vector<Texture>  textures;
    std::vector<Mesh>     meshes;
    std::vector<Lamp>     lamps;
    Sun                   sun;
    Texture               sky;  // latitude and longitude, the first row straight down
    Camera                camera;
    std::vector<Known>    known;

    int  Add(Material m);
    int  Add(Texture t);
    vec3 SkyAt(const vec3& direction) const;
    void SkyOf(vec3 (*radiance)(const vec3& direction), int width = 128);
    bool HasSun() const { return sun.irradiance.x + sun.irradiance.y + sun.irradiance.z > 0.0f; }
};

// Makes one vertex of those with the same place, normal and uv. A mesh lit at its vertices pays for each one.
void JoinVertices(Mesh& mesh);

// Where a direction falls on the sky's map, and back.
vec2 SkyUv(const vec3& direction);
vec3 SkyDirection(const vec2& uv);

}  // namespace se::bake
