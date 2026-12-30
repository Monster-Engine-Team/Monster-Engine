#include "engine/ecs/SkySystem.h"

#include <cstdlib>
#include <memory>

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/renderer/IBLProcessor.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/SkyLight.h"
#include "engine/renderer/TonemappingPass.h"

namespace se {
namespace {

constexpr float kEyeKm = 0.002f;

bool Same(const ClearDay& a, const ClearDay& b) {
    return a.ToSun == b.ToSun && a.SunLight == b.SunLight && a.Haze == b.Haze &&
           a.Ground == b.Ground;
}

struct State {
    bool         on = false;
    ClearDay     shown;   // what the maps in use, or under way, were made for
    IBLData      making;  // those under way, but for the maps
    IBLRefresher maps;
    uint32_t     dfg = 0;

    // The renderer as it was before the sky.
    AtmosphereSettings       air;
    IBLData                  light;
    bool                     physical = false, srgb = false, adapts = false;
    TonemapOperator          tonemap = TonemapOperator::ACES;
    TonemappingPass::Applied exposure;
    glm::vec2                local{1.0f};
};
std::unique_ptr<State> state;

TonemappingPass* Tone(SceneRenderer& renderer) {
    auto* post = renderer.GetPostProcessPipeline();
    return post ? post->GetPass<TonemappingPass>() : nullptr;
}

void Begin(State& s, const ClearDay& day) {
    const AtmosphereSettings air = ClearDayAir(day);
    const auto sky = AtmosphereModel(air, 4).MakeSky(kEyeKm, air.ToSun, air.SunLight, air.ToMoon,
                                                     air.MoonLight, 4);
    // What the land sends up: the sun's and the sky's light on it, spread evenly.
    const glm::vec3 ground =
        day.Ground * (day.SunLight * glm::max(air.ToSun.y, 0.0f) + AtmosphereModel::SkyLight(sky)) /
        3.14159265f;
    const SkyPanorama seen = MakeSkyPanorama(sky, ground);

    s.making = {};
    for (int i = 0; i < 9; ++i) s.making.SphericalHarmonics[i] = seen.nine[i];
    s.making.AmbientFloorCut = 1.0f;  // only light that is there
    s.making.SkyOpen         = 2.0f;  // the atmosphere is what is seen, not these maps
    s.making.SkyColor        = sky.Radiance({0.0f, 1.0f, 0.0f});
    s.making.GroundColor     = ground;
    s.maps.Begin(seen.rgb.data(), seen.width, seen.height);
    s.shown = day;
}

void Use(State& s, SceneRenderer& renderer) {
    const IBLResult& maps = s.maps.Current();
    if (!s.dfg) s.dfg = IBLProcessor::GenerateDfgLut();
    s.making.EnvironmentCubemap     = maps.EnvironmentCubemap;
    s.making.EnvironmentCubemapSize = maps.CubemapSize;
    s.making.IrradianceCubemap      = maps.IrradianceCubemap;
    s.making.PrefilteredCubemap     = maps.PrefilteredCubemap;
    s.making.PrefilteredMipLevels   = maps.PrefilteredMipLevels;
    s.making.DfgLut                 = s.dfg;
    renderer.SetEnvironmentLighting(s.making);
}

// SE_EXPOSURE: the one the picture keeps, so that the light of two pictures can be compared. 0: it follows the picture.
float FixedExposure() {
    static const float fixed = [] {
        const char* set = std::getenv("SE_EXPOSURE");
        return set ? static_cast<float>(std::atof(set)) : 0.0f;
    }();
    return fixed;
}

void SetExposure(TonemappingPass& tone) {
    if (const float fixed = FixedExposure(); fixed > 0.0f) {
        tone.SetAutoExposure(true, 0.22f, fixed, fixed);
        tone.SetLocalExposure(1.0f, 1.0f);
        return;
    }
    tone.SetAutoExposure(true, 0.22f, 0.45f, 8.0f);
    tone.SetLocalExposure(0.8f, 0.6f);  // shade beside sunlit ground stays readable
}

void PutBack(State& s, SceneRenderer& renderer) {
    renderer.SetAtmosphere(s.air);
    renderer.SetEnvironmentLighting(s.light);
    renderer.SetPhysicalShading(s.physical);
    if (auto* tone = Tone(renderer)) {
        tone->SetOutputSrgb(s.srgb);
        tone->SetOperator(s.tonemap);
        tone->SetAutoExposure(s.adapts, s.exposure.key, s.exposure.minExposure,
                              s.exposure.maxExposure);
        tone->SetLocalExposure(s.local.x, s.local.y);
    }
    s.on = false;
}

}  // namespace

void SkySystem::Apply(Scene& scene, SceneRenderer& renderer) {
    const SkyComponent* sky = nullptr;
    for (const auto entity : scene.GetRegistry().view<SkyComponent>()) {
        const auto& one = scene.GetRegistry().get<SkyComponent>(entity);
        if (one.Enabled) sky = &one;
    }
    if (!sky) {
        if (state && state->on) PutBack(*state, renderer);
        return;
    }

    if (!state) state = std::make_unique<State>();
    State&     s     = *state;
    const bool first = !s.on;
    if (first) {
        s.on       = true;
        s.air      = renderer.GetAtmosphere();
        s.light    = renderer.GetGivenEnvironmentLighting();
        s.physical = renderer.IsPhysicalShading();
        if (auto* tone = Tone(renderer)) {
            s.srgb     = tone->IsOutputSrgb();
            s.tonemap  = tone->GetOperator();
            s.adapts   = tone->IsAutoExposure();
            s.exposure = tone->GetApplied();
            s.local    = tone->GetLocalExposure();
        }
    }

    const auto sun = renderer.GetDirectionalLight();
    ClearDay   day;
    day.ToSun    = sun.Active ? -glm::vec3(sun.Direction) : glm::vec3(0.0f, 1.0f, 0.0f);
    day.SunLight = sun.Active ? glm::vec3(sun.Color) * renderer.GetSunIntensity() : glm::vec3(0.0f);
    day.Haze     = glm::clamp(sky->Haze, 0.0f, 1.0f);
    day.Ground   = sky->Ground;

    // The first maps at once; after that a piece a frame, so that a sun being turned does not stop
    // the picture.
    if (first) {
        while (s.maps.Busy()) s.maps.Step();
        Begin(s, day);
        while (s.maps.Busy()) s.maps.Step();
        Use(s, renderer);
    } else if (s.maps.Busy()) {
        if (s.maps.Step()) Use(s, renderer);
    } else if (!Same(day, s.shown)) {
        Begin(s, day);
    }

    renderer.SetAtmosphere(ClearDayAir(day));
    renderer.SetPhysicalShading(true);
    if (auto* tone = Tone(renderer)) {
        tone->SetOutputSrgb(true);
        tone->SetOperator(TonemapOperator::PbrNeutral);
        SetExposure(*tone);
        if (first) tone->SnapAdaptation();
    }
}

void SkySystem::Shutdown() {
    if (!state) return;
    state->maps.Release();
    if (state->dfg) glDeleteTextures(1, &state->dfg);
    state.reset();
}

}  // namespace se
