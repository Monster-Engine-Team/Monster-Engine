#include "engine/audio/AudioSystem.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>
#include <AL/efx.h>

#include <algorithm>
#include <cmath>

#include "engine/Log.h"
#include "engine/audio/Audio.h"
#include "engine/audio/AudioManager.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef SE_OPENAL_DLL
#define SE_OPENAL_DLL "OpenAL32.dll"
#endif

// Audio may run before (or without) the engine log, in tools and tests.
#define SE_AUDIO_WARN(...)                        \
    do {                                          \
        if (::se::Logger()) SE_LOG_WARN(__VA_ARGS__); \
    } while (0)

namespace se {

AudioSystem* AudioSystem::instance_ = nullptr;

namespace {

LPALGENFILTERS                   pGenFilters    = nullptr;
LPALDELETEFILTERS                pDeleteFilters = nullptr;
LPALFILTERI                      pFilteri       = nullptr;
LPALFILTERF                      pFilterf       = nullptr;
LPALGENEFFECTS                   pGenEffects    = nullptr;
LPALDELETEEFFECTS                pDeleteEffects = nullptr;
LPALEFFECTI                      pEffecti       = nullptr;
LPALEFFECTF                      pEffectf       = nullptr;
LPALGENAUXILIARYEFFECTSLOTS      pGenSlots      = nullptr;
LPALDELETEAUXILIARYEFFECTSLOTS   pDeleteSlots   = nullptr;
LPALAUXILIARYEFFECTSLOTI         pSloti         = nullptr;
LPALAUXILIARYEFFECTSLOTF         pSlotf         = nullptr;
LPALCLOOPBACKOPENDEVICESOFT      pLoopbackOpen  = nullptr;
LPALCISRENDERFORMATSUPPORTEDSOFT pFormatOk      = nullptr;
LPALCRENDERSAMPLESSOFT           pRender        = nullptr;

// OpenAL32.dll is delay-loaded: the first AL call would raise a structured exception if the DLL is
// not beside the program. Loading it here first turns that into a plain "no audio".
bool RuntimePresent() {
#ifdef _WIN32
    static const bool present = LoadLibraryA(SE_OPENAL_DLL) != nullptr;
    return present;
#else
    return true;
#endif
}

ALCdevice* Device(void* p) {
    return static_cast<ALCdevice*>(p);
}

template <typename T>
T Proc(const char* name) {
    return reinterpret_cast<T>(alGetProcAddress(name));
}
template <typename T>
T DeviceProc(ALCdevice* device, const char* name) {
    return reinterpret_cast<T>(alcGetProcAddress(device, name));
}

bool Usable(const SoundDesc& d) {
    return d.clip && d.clip->Buffer() != 0;
}

}  // namespace

bool AudioSystem::Initialise(const AudioOptions& options) {
    if (instance_) return true;
    instance_ = new AudioSystem();
    if (!instance_->Open(options)) {
        Destroy();
        return false;
    }
    return true;
}

void AudioSystem::Destroy() {
    if (!instance_) return;
    instance_->Close();  // while instance_ is set, so the clips can free their buffers
    delete instance_;
    instance_ = nullptr;
}

AudioSystem* AudioSystem::GetAudioSystem() {
    return instance_;
}

AudioSystem::~AudioSystem() = default;

bool AudioSystem::Open(const AudioOptions& options) {
    if (!RuntimePresent()) {
        SE_AUDIO_WARN("Audio: {} not found beside the program; running silent", SE_OPENAL_DLL);
        return false;
    }
    std::vector<ALCint> attrs;
    if (options.hrtf != HrtfMode::Auto) {
        attrs.insert(attrs.end(), {ALC_HRTF_SOFT, options.hrtf == HrtfMode::On ? ALC_TRUE : ALC_FALSE});
    }
    ALCdevice* device = nullptr;
    if (options.loopback) {
        pLoopbackOpen = DeviceProc<LPALCLOOPBACKOPENDEVICESOFT>(nullptr, "alcLoopbackOpenDeviceSOFT");
        pFormatOk     = DeviceProc<LPALCISRENDERFORMATSUPPORTEDSOFT>(nullptr, "alcIsRenderFormatSupportedSOFT");
        pRender       = DeviceProc<LPALCRENDERSAMPLESSOFT>(nullptr, "alcRenderSamplesSOFT");
        if (!pLoopbackOpen || !pRender) {
            SE_AUDIO_WARN("Audio: no loopback device (ALC_SOFT_loopback missing)");
            return false;
        }
        device = pLoopbackOpen(nullptr);
        if (device && pFormatOk && !pFormatOk(device, options.loopbackRate, ALC_STEREO_SOFT, ALC_FLOAT_SOFT)) {
            alcCloseDevice(device);
            device = nullptr;
        }
        attrs.insert(attrs.end(), {ALC_FORMAT_CHANNELS_SOFT, ALC_STEREO_SOFT, ALC_FORMAT_TYPE_SOFT, ALC_FLOAT_SOFT,
                                   ALC_FREQUENCY, options.loopbackRate});
        loopback_ = true;
    } else {
        device = alcOpenDevice(nullptr);
    }
    if (!device) {
        SE_AUDIO_WARN("Audio: no output device; running silent");
        return false;
    }
    device_ = device;
    attrs.insert(attrs.end(), {ALC_MONO_SOURCES, std::max(options.voices, 1), ALC_MAX_AUXILIARY_SENDS, 1, 0});
    auto* context = alcCreateContext(device, attrs.data());
    if (!context || alcMakeContextCurrent(context) != ALC_TRUE) {
        if (context) alcDestroyContext(context);
        SE_AUDIO_WARN("Audio: cannot make an OpenAL context");
        return false;
    }
    context_ = context;

    const ALCchar* name = nullptr;
    if (alcIsExtensionPresent(device, "ALC_ENUMERATE_ALL_EXT")) name = alcGetString(device, ALC_ALL_DEVICES_SPECIFIER);
    if (!name) name = alcGetString(device, ALC_DEVICE_SPECIFIER);
    deviceName_ = name ? name : "";
    ALCint rate = 0;
    alcGetIntegerv(device, ALC_FREQUENCY, 1, &rate);
    sampleRate_ = rate;

    efx_ = alcIsExtensionPresent(device, "ALC_EXT_EFX") == ALC_TRUE;
    if (efx_) {
        pGenFilters    = Proc<LPALGENFILTERS>("alGenFilters");
        pDeleteFilters = Proc<LPALDELETEFILTERS>("alDeleteFilters");
        pFilteri       = Proc<LPALFILTERI>("alFilteri");
        pFilterf       = Proc<LPALFILTERF>("alFilterf");
        efx_           = pGenFilters && pDeleteFilters && pFilteri && pFilterf;
    }
    // The reverberation: one effect on one auxiliary slot, every voice sending to it.
    if (efx_) {
        pGenEffects    = Proc<LPALGENEFFECTS>("alGenEffects");
        pDeleteEffects = Proc<LPALDELETEEFFECTS>("alDeleteEffects");
        pEffecti       = Proc<LPALEFFECTI>("alEffecti");
        pEffectf       = Proc<LPALEFFECTF>("alEffectf");
        pGenSlots      = Proc<LPALGENAUXILIARYEFFECTSLOTS>("alGenAuxiliaryEffectSlots");
        pDeleteSlots   = Proc<LPALDELETEAUXILIARYEFFECTSLOTS>("alDeleteAuxiliaryEffectSlots");
        pSloti         = Proc<LPALAUXILIARYEFFECTSLOTI>("alAuxiliaryEffectSloti");
        pSlotf         = Proc<LPALAUXILIARYEFFECTSLOTF>("alAuxiliaryEffectSlotf");
        if (pGenEffects && pDeleteEffects && pEffecti && pEffectf && pGenSlots && pDeleteSlots && pSloti && pSlotf) {
            alGetError();
            ALuint effect = 0, slot = 0;
            pGenEffects(1, &effect);
            pEffecti(effect, AL_EFFECT_TYPE, AL_EFFECT_REVERB);
            pGenSlots(1, &slot);
            if (alGetError() == AL_NO_ERROR && effect && slot) {
                reverbEffect_ = effect, reverbSlot_ = slot;
                pSloti(slot, AL_EFFECTSLOT_AUXILIARY_SEND_AUTO, AL_FALSE);  // the game says how much each sound sends
                pSlotf(slot, AL_EFFECTSLOT_GAIN, 0.0f);
            } else {
                if (slot) pDeleteSlots(1, &slot);
                if (effect) pDeleteEffects(1, &effect);
            }
        }
    }

    alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);
    alSpeedOfSound(options.speedOfSound);
    alDopplerFactor(options.dopplerFactor);

    alGetError();
    voices_.reserve(static_cast<size_t>(std::max(options.voices, 1)));
    for (int i = 0; i < std::max(options.voices, 1); ++i) {
        Voice  v;
        ALuint source = 0;
        alGenSources(1, &source);
        if (alGetError() != AL_NO_ERROR) break;  // the device holds fewer: keep what we got
        v.source = source;
        if (efx_) {
            ALuint filter = 0;
            pGenFilters(1, &filter);
            pFilteri(filter, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
            if (alGetError() == AL_NO_ERROR) v.filter = filter;
            if (reverbSlot_) {
                ALuint send = 0;
                pGenFilters(1, &send);
                pFilteri(send, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
                if (alGetError() == AL_NO_ERROR) v.send = send;
            }
        }
        voices_.push_back(v);
    }
    if (voices_.empty()) {
        SE_AUDIO_WARN("Audio: the device gave no sources");
        return false;
    }
    SetMasterVolume(masterVolume_);
    SetListener(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    if (Logger()) {
        SE_LOG_INFO("Audio: '{}' {} Hz, {} voices, HRTF {}, low-pass {}, reverb {}{}", deviceName_, sampleRate_, voices_.size(),
                    HrtfActive() ? "on" : "off", efx_ ? "yes" : "no", reverbSlot_ ? "yes" : "no", loopback_ ? ", loopback" : "");
    }
    return true;
}

void AudioSystem::Close() {
    if (!device_) return;  // nothing of OpenAL was touched (the DLL may not even be there)
    if (context_) {
        StopAll();
        AudioManager::Clear();
        for (auto& v : voices_) {
            ALuint s = v.source;
            alDeleteSources(1, &s);
            if (v.filter && pDeleteFilters) {
                ALuint f = v.filter;
                pDeleteFilters(1, &f);
            }
            if (v.send && pDeleteFilters) {
                ALuint f = v.send;
                pDeleteFilters(1, &f);
            }
        }
        voices_.clear();
        if (reverbSlot_) {
            ALuint slot = reverbSlot_, effect = reverbEffect_;
            pSloti(slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
            pDeleteSlots(1, &slot);
            pDeleteEffects(1, &effect);
            reverbSlot_ = reverbEffect_ = 0;
        }
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(static_cast<ALCcontext*>(context_));
        context_ = nullptr;
    }
    alcCloseDevice(Device(device_));
    device_ = nullptr;
}

void AudioSystem::SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up,
                              const glm::vec3& velocity) {
    listenerPosition_ = position;
    if (!context_) return;
    glm::vec3 f = glm::length(forward) > 1e-6f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f);
    glm::vec3 u = glm::length(up) > 1e-6f ? glm::normalize(up) : glm::vec3(0.0f, 1.0f, 0.0f);
    if (std::abs(glm::dot(f, u)) > 0.999f) u = std::abs(f.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
    const ALfloat orientation[6] = {f.x, f.y, f.z, u.x, u.y, u.z};
    alListener3f(AL_POSITION, position.x, position.y, position.z);
    alListener3f(AL_VELOCITY, velocity.x, velocity.y, velocity.z);
    alListenerfv(AL_ORIENTATION, orientation);
}

SoundId AudioSystem::Play(const SoundDesc& desc) {
    if (!context_ || !Usable(desc)) return 0;
    const SoundId id = nextId_++;
    if (nextId_ == 0) nextId_ = 1;
    if (desc.delay > 0.0f) {
        waiting_.push_back({id, desc, desc.delay});
        return id;
    }
    return Start(id, desc) ? id : 0;
}

bool AudioSystem::IsPlaying(SoundId id) const {
    if (id == 0) return false;
    for (const auto& w : waiting_)
        if (w.id == id) return true;
    const Voice* v = Find(id);
    return v && Sounding(*v);
}

void AudioSystem::Stop(SoundId id) {
    if (id == 0) return;
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), [id](const Waiting& w) { return w.id == id; }),
                   waiting_.end());
    if (Voice* v = Find(id)) Free(*v);
}

void AudioSystem::StopClip(const AudioClip* clip) {
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(),
                                  [clip](const Waiting& w) { return w.desc.clip == clip; }),
                   waiting_.end());
    for (auto& v : voices_)
        if (v.busy && v.desc.clip == clip) Free(v);
}

void AudioSystem::StopAll() {
    waiting_.clear();
    for (auto& v : voices_)
        if (v.busy) Free(v);
}

void AudioSystem::SetPosition(SoundId id, const glm::vec3& position, const glm::vec3& velocity) {
    for (auto& w : waiting_)
        if (w.id == id) w.desc.position = position, w.desc.velocity = velocity;
    if (Voice* v = Find(id)) {
        v->desc.position = position, v->desc.velocity = velocity;
        alSource3f(v->source, AL_POSITION, position.x, position.y, position.z);
        alSource3f(v->source, AL_VELOCITY, velocity.x, velocity.y, velocity.z);
    }
}

void AudioSystem::SetVolume(SoundId id, float volume) {
    volume = std::max(0.0f, volume);
    for (auto& w : waiting_)
        if (w.id == id) w.desc.volume = volume;
    if (Voice* v = Find(id)) {
        v->desc.volume = volume;
        alSourcef(v->source, AL_GAIN, volume);
    }
}

void AudioSystem::SetPitch(SoundId id, float pitch) {
    for (auto& w : waiting_)
        if (w.id == id) w.desc.pitch = pitch;
    if (Voice* v = Find(id)) {
        v->desc.pitch = pitch;
        alSourcef(v->source, AL_PITCH, std::max(pitch, 0.01f));
    }
}

void AudioSystem::SetLowpass(SoundId id, float lowpass) {
    for (auto& w : waiting_)
        if (w.id == id) w.desc.lowpass = lowpass;
    if (Voice* v = Find(id)) {
        v->desc.lowpass = lowpass;
        Apply(*v);
    }
}

void AudioSystem::Update(float dtSeconds) {
    if (!context_) return;
    for (auto& v : voices_)
        if (v.busy && !Sounding(v)) Free(v);
    if (waiting_.empty()) return;
    // Start in the order they were asked for; a start may steal, so take them out first.
    std::vector<Waiting> due;
    for (auto it = waiting_.begin(); it != waiting_.end();) {
        it->in -= dtSeconds;
        if (it->in <= 0.0f) {
            due.push_back(*it);
            it = waiting_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& w : due)
        if (Usable(w.desc)) Start(w.id, w.desc);
}

void AudioSystem::SetMasterVolume(float volume) {
    masterVolume_ = std::clamp(volume, 0.0f, 1.0f);
    if (context_) alListenerf(AL_GAIN, muted_ ? 0.0f : masterVolume_);
}

void AudioSystem::SetMuted(bool muted) {
    muted_ = muted;
    SetMasterVolume(masterVolume_);
}

void AudioSystem::SetReverb(const ReverbDesc& r) {
    auto same = [](float a, float b) { return std::abs(a - b) <= 1e-3f * std::max(1.0f, std::abs(b)); };
    if (reverbSet_ && same(r.gain, reverb_.gain) && same(r.decayTime, reverb_.decayTime) && same(r.decayHFRatio, reverb_.decayHFRatio) &&
        same(r.gainHF, reverb_.gainHF) && same(r.density, reverb_.density) && same(r.diffusion, reverb_.diffusion) &&
        same(r.reflectionsGain, reverb_.reflectionsGain) && same(r.reflectionsDelay, reverb_.reflectionsDelay) &&
        same(r.lateGain, reverb_.lateGain) && same(r.lateDelay, reverb_.lateDelay) && same(r.airAbsorptionHF, reverb_.airAbsorptionHF))
        return;
    reverb_    = r;
    reverbSet_ = true;
    if (!reverbSlot_) return;
    const ALuint e = reverbEffect_;
    pEffectf(e, AL_REVERB_DENSITY, std::clamp(r.density, 0.0f, 1.0f));
    pEffectf(e, AL_REVERB_DIFFUSION, std::clamp(r.diffusion, 0.0f, 1.0f));
    pEffectf(e, AL_REVERB_GAIN, 1.0f);  // (the level is the slot's, below)
    pEffectf(e, AL_REVERB_GAINHF, std::clamp(r.gainHF, 0.0f, 1.0f));
    pEffectf(e, AL_REVERB_DECAY_TIME, std::clamp(r.decayTime, 0.1f, 20.0f));
    pEffectf(e, AL_REVERB_DECAY_HFRATIO, std::clamp(r.decayHFRatio, 0.1f, 2.0f));
    pEffectf(e, AL_REVERB_REFLECTIONS_GAIN, std::clamp(r.reflectionsGain, 0.0f, 3.16f));
    pEffectf(e, AL_REVERB_REFLECTIONS_DELAY, std::clamp(r.reflectionsDelay, 0.0f, 0.3f));
    pEffectf(e, AL_REVERB_LATE_REVERB_GAIN, std::clamp(r.lateGain, 0.0f, 10.0f));
    pEffectf(e, AL_REVERB_LATE_REVERB_DELAY, std::clamp(r.lateDelay, 0.0f, 0.1f));
    pEffectf(e, AL_REVERB_AIR_ABSORPTION_GAINHF, std::clamp(r.airAbsorptionHF, 0.892f, 1.0f));
    pSloti(reverbSlot_, AL_EFFECTSLOT_EFFECT, static_cast<ALint>(e));  // (copies the effect's values)
    pSlotf(reverbSlot_, AL_EFFECTSLOT_GAIN, std::clamp(r.gain, 0.0f, 1.0f));
}

AudioStats AudioSystem::Stats() const {
    AudioStats s;
    s.voices = static_cast<int>(voices_.size());
    for (const auto& v : voices_)
        if (v.busy && Sounding(v)) ++s.playing;
    s.waiting = static_cast<int>(waiting_.size());
    s.started = started_, s.dropped = dropped_, s.stolen = stolen_;
    return s;
}

bool AudioSystem::HrtfActive() const {
    if (!device_) return false;
    ALCint on = ALC_FALSE;
    alcGetIntegerv(Device(device_), ALC_HRTF_SOFT, 1, &on);
    return on == ALC_TRUE;
}

bool AudioSystem::Render(float* out, int frames) {
    if (!loopback_ || !device_ || !pRender || !out || frames <= 0) return false;
    pRender(Device(device_), out, frames);
    return true;
}

bool AudioSystem::Start(SoundId id, const SoundDesc& desc) {
    Voice* slot = nullptr;
    for (auto& v : voices_) {
        if (v.busy && Sounding(v)) continue;
        if (v.busy) Free(v);
        slot = &v;
        break;
    }
    if (!slot) {
        // Every voice is sounding: the least important gives its voice up, if it matters less than this.
        Voice* weakest     = nullptr;
        float  weakestHear = 0.0f;
        for (auto& v : voices_) {
            const float hear = Audibility(v.desc);
            if (!weakest || v.desc.priority < weakest->desc.priority ||
                (v.desc.priority == weakest->desc.priority && hear < weakestHear)) {
                weakest = &v, weakestHear = hear;
            }
        }
        const float hear = Audibility(desc);
        if (!weakest || weakest->desc.priority > desc.priority ||
            (weakest->desc.priority == desc.priority && weakestHear >= hear)) {
            ++dropped_;
            return false;
        }
        Free(*weakest);
        ++stolen_;
        slot = weakest;
    }
    slot->id   = id;
    slot->desc = desc;
    slot->busy = true;
    alSourcei(slot->source, AL_BUFFER, static_cast<ALint>(desc.clip->Buffer()));
    Apply(*slot);
    alSourcePlay(slot->source);
    ++started_;
    return true;
}

void AudioSystem::Apply(Voice& v) {
    const SoundDesc& d = v.desc;
    const ALuint     s = v.source;
    alSourcei(s, AL_SOURCE_RELATIVE, d.relative ? AL_TRUE : AL_FALSE);
    alSource3f(s, AL_POSITION, d.position.x, d.position.y, d.position.z);
    alSource3f(s, AL_VELOCITY, d.velocity.x, d.velocity.y, d.velocity.z);
    alSourcef(s, AL_GAIN, std::max(0.0f, d.volume));
    alSourcef(s, AL_PITCH, std::max(d.pitch, 0.01f));
    alSourcei(s, AL_LOOPING, d.loop ? AL_TRUE : AL_FALSE);
    alSourcef(s, AL_REFERENCE_DISTANCE, std::max(d.referenceDistance, 0.001f));
    alSourcef(s, AL_MAX_DISTANCE, std::max(d.maxDistance, d.referenceDistance));
    // Rolloff 0 keeps the direction (panning, HRTF) and drops the distance loss.
    alSourcef(s, AL_ROLLOFF_FACTOR, d.attenuate ? std::max(d.rolloff, 0.0f) : 0.0f);
    if (efx_ && v.filter) {
        const float hf = std::clamp(d.lowpass, 0.0f, 1.0f);
        if (hf < 0.999f) {
            pFilterf(v.filter, AL_LOWPASS_GAIN, 1.0f);
            pFilterf(v.filter, AL_LOWPASS_GAINHF, hf);
            alSourcei(s, AL_DIRECT_FILTER, static_cast<ALint>(v.filter));  // copies the filter's values
        } else {
            alSourcei(s, AL_DIRECT_FILTER, AL_FILTER_NULL);
        }
    }
    if (reverbSlot_ && v.send) {
        const float send = d.relative ? 0.0f : std::clamp(d.reverbSend, 0.0f, 1.0f);
        if (send > 0.0f) {
            pFilterf(v.send, AL_LOWPASS_GAIN, send);
            pFilterf(v.send, AL_LOWPASS_GAINHF, std::clamp(d.lowpass, 0.0f, 1.0f));
            alSource3i(s, AL_AUXILIARY_SEND_FILTER, static_cast<ALint>(reverbSlot_), 0, static_cast<ALint>(v.send));
        } else {
            alSource3i(s, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
        }
    }
}

void AudioSystem::Free(Voice& v) {
    alSourceStop(v.source);
    alSourcei(v.source, AL_BUFFER, 0);
    v.busy = false;
    v.id   = 0;
    v.desc = SoundDesc{};
}

bool AudioSystem::Sounding(const Voice& v) const {
    if (!v.busy) return false;
    ALint state = AL_STOPPED;
    alGetSourcei(v.source, AL_SOURCE_STATE, &state);
    return state == AL_PLAYING || state == AL_PAUSED;
}

float AudioSystem::Audibility(const SoundDesc& d) const {
    float gain = std::max(0.0f, d.volume);
    if (d.attenuate && !d.relative) {
        // Same law as AL_INVERSE_DISTANCE_CLAMPED.
        const float ref  = std::max(d.referenceDistance, 0.001f);
        const float dist = std::clamp(glm::length(d.position - listenerPosition_), ref, std::max(d.maxDistance, ref));
        gain *= ref / (ref + std::max(d.rolloff, 0.0f) * (dist - ref));
    }
    return gain;
}

AudioSystem::Voice* AudioSystem::Find(SoundId id) {
    if (id == 0) return nullptr;
    for (auto& v : voices_)
        if (v.busy && v.id == id) return &v;
    return nullptr;
}

const AudioSystem::Voice* AudioSystem::Find(SoundId id) const {
    if (id == 0) return nullptr;
    for (const auto& v : voices_)
        if (v.busy && v.id == id) return &v;
    return nullptr;
}

}  // namespace se
