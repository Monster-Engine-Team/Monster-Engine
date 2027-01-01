#include "engine/ecs/SkySystem.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include "engine/renderer/ColorGradingPass.h"
#include <memory>

#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/renderer/ClusterRenderer.h"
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
    glm::vec4                grade{};
    bool                     neutral = false;
    bool                     weather = false;
    CloudSettings            clouds;
    glm::vec4                fog{};
    float                    shadow = 1.f, voxel = 0.f;
    glm::vec4                cameraLod{}, shadowLod{};
    bool                     sceneLights = false;
    std::vector<SceneRenderer::PointLightData> savedLights, lamps;
};
std::unique_ptr<State> state;

TonemappingPass* Tone(SceneRenderer& renderer) {
    auto* post = renderer.GetPostProcessPipeline();
    return post ? post->GetPass<TonemappingPass>() : nullptr;
}

// An additive black offset before adaptation is amplified as the eye adjusts to a dark room.
void SetNeutral(State& s, SceneRenderer& renderer, bool on) {
    if (s.neutral == on) return;
    auto* post = renderer.GetPostProcessPipeline();
    auto* grade = post ? post->GetPass<ColorGradingPass>() : nullptr;
    if (!grade) return;
    if (on) s.grade = {grade->Contrast(), grade->Brightness(), grade->Shadows(), grade->Highlights()};
    grade->Contrast() = on ? 1.0f : s.grade.x;
    grade->Brightness() = on ? 0.0f : s.grade.y;
    grade->Shadows() = on ? 0.0f : s.grade.z;
    grade->Highlights() = on ? 0.0f : s.grade.w;
    s.neutral = on;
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

void SetExposure(TonemappingPass& tone, float ceiling, float key) {
    if (const float fixed = FixedExposure(); fixed > 0.0f) {
        tone.SetAutoExposure(true, 0.22f, fixed, fixed);
        tone.SetLocalExposure(1.0f, 1.0f);
        return;
    }
    tone.SetAutoExposure(true, std::isfinite(key) ? glm::clamp(key, 0.01f, 1.f) : 0.22f, 0.45f, std::isfinite(ceiling) ? glm::clamp(ceiling, 0.45f, 128.f) : 8.f);
    tone.SetLocalExposure(0.8f, 0.6f);  // shade beside sunlit ground stays readable
}

void Weather(State& s, SceneRenderer& renderer, const SkyComponent* sky) {
    if (!sky || !sky->SceneWeather) {
        if (!s.weather) return;
        renderer.SetClouds(s.clouds);
        renderer.SetHeightFog(s.fog.x, s.fog.y, s.fog.z, s.fog.w);
        renderer.SetShadowStrength(s.shadow);
        renderer.SetSceneGiVoxel(s.voxel);
        renderer.Clusters().SetDistanceLod(s.cameraLod, s.shadowLod);
        s.weather = false;
        return;
    }
    if (!s.weather) {
        s.clouds = renderer.GetClouds();
        s.fog = renderer.GetHeightFog();
        s.shadow = renderer.GetShadowStrength();
        s.voxel = renderer.SceneGiVoxel();
        s.cameraLod = renderer.Clusters().CameraLod();
        s.shadowLod = renderer.Clusters().ShadowLod();
        s.weather = true;
    }
    const auto safe = [](float v, float lo, float hi) { return std::isfinite(v) ? glm::clamp(v, lo, hi) : lo; };
    CloudSettings clouds;
    clouds.Enabled = clouds.Layer = sky->CloudLayer;
    clouds.Coverage = safe(sky->CloudCoverage, 0.f, 1.f);
    clouds.LayerBase = safe(sky->CloudBase, 0.f, 30000.f);
    clouds.LayerTop = safe(sky->CloudTop, clouds.LayerBase + 1.f, 30001.f);
    renderer.SetClouds(clouds);
    renderer.SetHeightFog(safe(sky->FogDensity, 0.f, 1.f), safe(sky->FogFalloff, 0.f, 10.f),
                          std::isfinite(sky->FogBase) ? sky->FogBase : 0.f, safe(sky->FogFar, 1.f, 100000.f));
    renderer.SetShadowStrength(safe(sky->ShadowStrength, 0.f, 1.f));
    renderer.SetSceneGiVoxel(safe(sky->GiVoxel, 0.f, 10.f));
    renderer.Clusters().SetDistanceLod(sky->CameraLod, sky->ShadowLod);
}

void PutBack(State& s, SceneRenderer& renderer) {
    Weather(s, renderer, nullptr);
    renderer.SetAtmosphere(s.air);
    renderer.SetEnvironmentLighting(s.light);
    SetNeutral(s, renderer, false);
    renderer.SetPhysicalShading(s.physical);
    renderer.SetSceneGiReach(0.0f);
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
    const auto lights = scene.GetRegistry().view<TransformComponent, PointLightComponent>();
    if (lights.begin() != lights.end()) {
        if (!state) state = std::make_unique<State>();
        auto& s = *state;
        if (!s.sceneLights) s.savedLights = renderer.GetGivenPointLights();
        s.sceneLights = true;
        s.lamps.clear();
        for (auto e : lights) {
            const auto& lamp = lights.get<PointLightComponent>(e);
            if (!lamp.Enabled || !(lamp.Range > 0.f && lamp.Intensity > 0.f)) continue;
            const auto& world = lights.get<TransformComponent>(e).WorldMatrix;
            const glm::vec3 position(world[3]);
            if (!std::isfinite(lamp.Intensity + lamp.Range) || !std::isfinite(glm::dot(lamp.Color, lamp.Color)) ||
                !std::isfinite(glm::dot(position, position))) continue;
            s.lamps.push_back({position, lamp.Range, lamp.Color, lamp.Intensity});
            if (s.lamps.size() == SceneRenderer::kMaxPointLights) break;
        }
        const auto& given = renderer.GetGivenPointLights();
        if (given.size() != s.lamps.size() || !std::equal(given.begin(), given.end(), s.lamps.begin(), [](const auto& a, const auto& b) {
                return a.Position == b.Position && a.Range == b.Range && a.Color == b.Color && a.Intensity == b.Intensity && a.ConeCos == b.ConeCos;
            })) renderer.SetPointLights(s.lamps);
    } else if (state && state->sceneLights) {
        renderer.SetPointLights(state->savedLights);
        state->sceneLights = false;
    }
    const SkyComponent* sky = nullptr;
    for (const auto entity : scene.GetRegistry().view<SkyComponent>()) {
        const auto& one = scene.GetRegistry().get<SkyComponent>(entity);
        if (one.Enabled) sky = &one;
    }
    auto* post = renderer.GetPostProcessPipeline();
    if (auto* pass = post ? post->GetPass<AtmospherePass>() : nullptr) {
        pass->ClearShelters();
        if (sky) {
            const auto shelters = scene.GetRegistry().view<TransformComponent, SkyShelterComponent>();
            for (auto e : shelters) {
                const auto& box = shelters.get<SkyShelterComponent>(e);
                if (!glm::all(glm::greaterThan(box.HalfSize, glm::vec3(0.f))) || !std::isfinite(box.SkyShare)) continue;
                auto world = shelters.get<TransformComponent>(e).WorldMatrix;
                for (int i = 0; i < 3; ++i) world[i] *= box.HalfSize[i];
                const float volume = glm::determinant(glm::mat3(world));
                if (std::isfinite(volume) && std::abs(volume) > 1.e-7f) pass->AddShelter(glm::inverse(world), box.SkyShare);
            }
        }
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
    SetNeutral(s, renderer, sky->NeutralGrade);
    renderer.SetPhysicalShading(true);
    renderer.SetSceneGiReach(sky->LightReach);
    Weather(s, renderer, sky);
    if (auto* tone = Tone(renderer)) {
        tone->SetOutputSrgb(true);
        tone->SetOperator(sky->Film ? TonemapOperator::Film : TonemapOperator::PbrNeutral);
        SetExposure(*tone, sky->MaxExposure, sky->ExposureKey);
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
