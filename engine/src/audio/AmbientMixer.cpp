#include "engine/audio/AmbientMixer.h"

#include <algorithm>
#include <cmath>

#include "engine/audio/Acoustics.h"
#include "engine/audio/Audio.h"

namespace se {
namespace {

constexpr float kFadeSeconds = 0.24f;
constexpr float kPathSeconds = 0.18f;
constexpr float kHandoffSeconds = 0.8f;

bool Finite(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

float DistanceGain(const AmbientSource& s, const glm::vec3& ear) {
    if (s.reference == 0.0f) return 1.0f;
    const float d = glm::distance(s.position, ear);
    return s.reference / std::max(s.reference, d) * (1.0f - glm::smoothstep(0.72f * s.range, s.range, d));
}

}  // namespace

bool AmbientMixer::Loop(uint64_t key, const AmbientSource& source) {
    return key != 0 && Submit(key, source);
}

bool AmbientMixer::Trigger(const AmbientSource& source) {
    return Submit(0, source);
}

bool AmbientMixer::Submit(uint64_t key, const AmbientSource& s) {
    if (!s.clip || !s.clip->Buffer() || s.clip->Channels() != 1 || !Finite(s.position) || s.bus >= Frame{}.buses.size()) return false;
    if (!(s.gain > 0.0f && s.gain <= 4.0f && s.pitch > 0.0f && s.pitch <= 4.0f && s.send >= 0.0f && s.send <= 1.0f)) return false;
    if (!(s.reference >= 0.0f && s.range > s.reference && std::isfinite(s.range))) return false;
    Voice* free = nullptr;
    for (auto& v : voices_) {
        if (!v.source.clip && !free) free = &v;
        if (key && v.key == key && v.source.clip == s.clip && v.source.send == s.send) {
            v.source = s;
            v.submitted = true;
            return true;
        }
    }
    if (!free) return false;
    free->source = s;
    free->key = key;
    free->submitted = true;
    return true;
}

void AmbientMixer::Spatialize(Voice& v, const Frame& frame, float dt) {
    const auto& s = v.source;
    if (s.reference == 0.0f) {
        v.position = frame.listener + s.position;
        v.pathBands = glm::vec3(1.0f);
        return;
    }
    v.refresh -= dt;
    if (!v.id || v.refresh <= 0.0f) {
        const auto path = frame.propagation ? frame.propagation->Trace(s.position, frame.listener) : AmbientPropagation::Path{s.position};
        v.target = Finite(path.position) ? path.position : s.position;
        const auto air = acoustics::AirGains(glm::distance(s.position, frame.listener));
        v.pathBands = Finite(path.bands) ? glm::clamp(path.bands, 0.0f, 1.0f) * glm::vec3(air[0], air[1], air[2]) : glm::vec3(0.0f);
        v.refresh = kPathSeconds;
        if (!v.id) v.refresh *= 0.5f + 0.05f * static_cast<float>(v.key % 11);
    }
    v.position = v.id ? glm::mix(v.position, v.target, 1.0f - std::exp(-18.0f * dt)) : v.target;
}

void AmbientMixer::Mix(AudioSystem& audio, Voice& v, const Frame& frame, float dt) {
    const bool loop = v.key != 0;
    const auto& s = v.source;
    const float target = (v.submitted || !loop) ? s.gain * DistanceGain(s, frame.listener) : 0.0f;
    v.submitted = false;
    if (v.id && !audio.IsPlaying(v.id)) {
        v.id = 0;
        if (!loop || !target) {
            v = {};
            return;
        }
    }
    const float blend = 1.0f - std::exp(-dt / kFadeSeconds);
    // Smooth distance and gusts separately from membership. Complementary power ramps
    // keep the background level steady when two independent recordings trade places.
    if (target > 0.0f || !loop) v.gain = v.id ? glm::mix(v.gain, target, blend) : target;
    const float step = dt / kHandoffSeconds;
    v.presence = loop ? std::clamp(v.presence + (target > 0.0f ? step : -step), 0.0f, 1.0f) : 1.0f;
    const float fade = loop ? std::sqrt(glm::smoothstep(0.0f, 1.0f, v.presence)) : 1.0f;
    const float volume = v.gain * frame.gain * frame.buses[s.bus] * fade;
    if (!(volume > 0.0f && std::isfinite(volume))) {
        if (v.id) audio.Stop(v.id);
        v = {};
        return;
    }
    Spatialize(v, frame, dt);
    const glm::vec3 bands = glm::clamp(frame.transmission, 0.0f, 1.0f) * v.pathBands;
    v.bands = v.id ? glm::mix(v.bands, bands, blend) : bands;
    const float pitch = std::clamp(frame.pitch * s.pitch, 0.01f, 4.0f);
    if (!v.id) {
        SoundDesc d;
        d.clip = s.clip;
        d.position = v.position;
        d.volume = volume;
        d.pitch = pitch;
        d.bands = v.bands;
        d.sendBands = v.bands;
        d.loop = loop;
        d.attenuate = false;
        d.priority = loop ? 8 : 12;
        d.reverbSend = s.send;
        v.id = audio.Play(d);
        v.pitch = pitch;
        v.sentBands = v.bands;
        if (!v.id) v = {};
        return;
    }
    audio.SetPosition(v.id, v.position);
    audio.SetVolume(v.id, volume);
    if (pitch != v.pitch) audio.SetPitch(v.id, pitch);
    v.pitch = pitch;
    if (glm::any(glm::greaterThan(glm::abs(v.bands - v.sentBands), glm::vec3(0.003f)))) {
        audio.SetBands(v.id, v.bands, v.bands);
        v.sentBands = v.bands;
    }
}

void AmbientMixer::Update(const Frame& frame, float seconds) {
    auto* audio = AudioSystem::GetAudioSystem();
    if (!audio || !Finite(frame.listener) || !Finite(frame.transmission) || !std::isfinite(frame.pitch) || !std::isfinite(seconds)) {
        Stop();
        return;
    }
    const float dt = std::clamp(seconds, 0.0f, 0.25f);
    for (auto& v : voices_)
        if (v.source.clip) Mix(*audio, v, frame, dt);
}

void AmbientMixer::Stop() {
    auto* audio = AudioSystem::GetAudioSystem();
    for (auto& v : voices_) {
        if (audio && v.id) audio->Stop(v.id);
        v = {};
    }
}

}  // namespace se
