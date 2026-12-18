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
LPALEFFECTFV                     pEffectfv      = nullptr;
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

// The reverberation's numbers, one by one (to ease them and to tell how far they have moved).
constexpr float ReverbDesc::* kReverbScalars[] = {
    &ReverbDesc::gain,     &ReverbDesc::decayTime,        &ReverbDesc::decayHFRatio,     &ReverbDesc::gainHF,
    &ReverbDesc::density,  &ReverbDesc::diffusion,        &ReverbDesc::reflectionsGain,  &ReverbDesc::reflectionsDelay,
    &ReverbDesc::lateGain, &ReverbDesc::lateDelay,        &ReverbDesc::airAbsorptionHF,  &ReverbDesc::gainLF,
    &ReverbDesc::decayLFRatio, &ReverbDesc::echoTime,     &ReverbDesc::echoDepth,
};
// A pan for EAX: the listener's frame (x right, y up, z ahead), at most 1 long.
glm::vec3 Pan(const glm::vec3& p) {
    const float l = glm::length(p);
    return l > 1.0f ? p / l : p;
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
        pEffectfv      = Proc<LPALEFFECTFV>("alEffectfv");
        pGenSlots      = Proc<LPALGENAUXILIARYEFFECTSLOTS>("alGenAuxiliaryEffectSlots");
        pDeleteSlots   = Proc<LPALDELETEAUXILIARYEFFECTSLOTS>("alDeleteAuxiliaryEffectSlots");
        pSloti         = Proc<LPALAUXILIARYEFFECTSLOTI>("alAuxiliaryEffectSloti");
        pSlotf         = Proc<LPALAUXILIARYEFFECTSLOTF>("alAuxiliaryEffectSlotf");
        if (pGenEffects && pDeleteEffects && pEffecti && pEffectf && pGenSlots && pDeleteSlots && pSloti && pSlotf) {
            alGetError();
            ALuint effect = 0, slot = 0;
            pGenEffects(1, &effect);
            // EAX reverb where there is one (OpenAL Soft has): the bass apart, and where the
            // reflections and the late reverberation come from. Else the plain one.
            alGetError();
            pEffecti(effect, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
            eax_ = alGetError() == AL_NO_ERROR && pEffectfv != nullptr;
            if (!eax_) pEffecti(effect, AL_EFFECT_TYPE, AL_EFFECT_REVERB);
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
            pFilteri(filter, AL_FILTER_TYPE, AL_FILTER_BANDPASS);
            if (alGetError() == AL_NO_ERROR) v.filter = filter;
            if (reverbSlot_) {
                ALuint send = 0;
                pGenFilters(1, &send);
                pFilteri(send, AL_FILTER_TYPE, AL_FILTER_BANDPASS);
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
        SE_LOG_INFO("Audio: '{}' {} Hz, {} voices, HRTF {}, band filter {}, reverb {}{}", deviceName_, sampleRate_, voices_.size(),
                    HrtfActive() ? "on" : "off", efx_ ? "yes" : "no", reverbSlot_ ? (eax_ ? "EAX" : "plain") : "no", loopback_ ? ", loopback" : "");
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

void AudioSystem::SetBands(SoundId id, const glm::vec3& bands, const glm::vec3& sendBands) {
    for (auto& w : waiting_)
        if (w.id == id) w.desc.bands = bands, w.desc.sendBands = sendBands;
    if (Voice* v = Find(id)) {
        v->desc.bands = bands, v->desc.sendBands = sendBands;
        Apply(*v);
    }
}

glm::vec3 AudioSystem::BandFilter(const glm::vec3& bands, float lowpass) {
    const float lo = std::clamp(bands.x, 0.0f, 1.0f), mid = std::clamp(bands.y, 0.0f, 1.0f);
    const float hi = std::clamp(bands.z * std::clamp(lowpass, 0.0f, 1.0f), 0.0f, 1.0f);
    // The filter: its gain on everything, then under 250 Hz and over 5 kHz turned down from that.
    // The middle is the gain; it can be under the high or the low only by the gain going down.
    float g = std::max(mid, hi);
    if (lo > g) g = std::sqrt(lo * std::max(g, 1e-6f));  // (the low over the middle: halfway, in dB)
    if (g <= 1e-6f) return glm::vec3(0.0f);
    return {g, std::min(lo / g, 1.0f), std::min(hi / g, 1.0f)};
}

void AudioSystem::Update(float dtSeconds) {
    if (!context_) return;
    EaseReverb(dtSeconds);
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

void AudioSystem::SetReverb(const ReverbDesc& r, bool now) {
    reverbTarget_ = r;
    if (!reverbSet_ || now) {
        reverbNow_ = r;
        SendReverb(r);
    }
}

void AudioSystem::EaseReverb(float dt) {
    if (!reverbSet_) return;
    // A quarter of a second to come most of the way (as walking through a door).
    const float k = 1.0f - std::exp(-std::max(dt, 0.0f) / 0.25f);
    bool        moved = false, settled = true;
    for (auto f : kReverbScalars) {
        float&      now = reverbNow_.*f;
        const float to  = reverbTarget_.*f;
        now += (to - now) * k;
        // (Within half a percent it is there: closer than that is not heard.)
        if (std::abs(to - now) > std::max(0.005f * std::abs(to), 0.002f)) settled = false;
        // (Sent again once a number has moved 3% of itself, or 0.01 where it is small.)
        if (std::abs(now - reverb_.*f) > std::max(0.03f * std::abs(reverb_.*f), 0.01f)) moved = true;
    }
    for (auto p : {&ReverbDesc::reflectionsPan, &ReverbDesc::latePan}) {
        reverbNow_.*p += (reverbTarget_.*p - reverbNow_.*p) * k;
        if (glm::length(reverbTarget_.*p - reverbNow_.*p) > 0.01f) settled = false;
        if (glm::length(reverbNow_.*p - reverb_.*p) > 0.05f) moved = true;
    }
    if (settled) {
        // The last step, to where it was asked to be (not for a change too small to hear: a
        // camera bobbing in a room moves its numbers a few tenths of a percent).
        reverbNow_ = reverbTarget_;
        bool same  = glm::length(reverbNow_.reflectionsPan - reverb_.reflectionsPan) < 0.01f && glm::length(reverbNow_.latePan - reverb_.latePan) < 0.01f;
        for (auto f : kReverbScalars) same = same && std::abs(reverbNow_.*f - reverb_.*f) <= std::max(0.005f * std::abs(reverb_.*f), 0.002f);
        moved = moved || !same;
    }
    if (moved) SendReverb(reverbNow_);
}

void AudioSystem::SendReverb(const ReverbDesc& r) {
    reverb_    = r;
    reverbSet_ = true;
    if (!reverbSlot_) return;
    ++reverbSends_;
    const ALuint e = reverbEffect_;
    if (eax_) {
        pEffectf(e, AL_EAXREVERB_DENSITY, std::clamp(r.density, 0.0f, 1.0f));
        pEffectf(e, AL_EAXREVERB_DIFFUSION, std::clamp(r.diffusion, 0.0f, 1.0f));
        pEffectf(e, AL_EAXREVERB_GAIN, 1.0f);  // (the level is the slot's, below)
        pEffectf(e, AL_EAXREVERB_GAINHF, std::clamp(r.gainHF, 0.0f, 1.0f));
        pEffectf(e, AL_EAXREVERB_GAINLF, std::clamp(r.gainLF, 0.0f, 1.0f));
        pEffectf(e, AL_EAXREVERB_DECAY_TIME, std::clamp(r.decayTime, 0.1f, 20.0f));
        pEffectf(e, AL_EAXREVERB_DECAY_HFRATIO, std::clamp(r.decayHFRatio, 0.1f, 2.0f));
        pEffectf(e, AL_EAXREVERB_DECAY_LFRATIO, std::clamp(r.decayLFRatio, 0.1f, 2.0f));
        pEffectf(e, AL_EAXREVERB_REFLECTIONS_GAIN, std::clamp(r.reflectionsGain, 0.0f, 3.16f));
        pEffectf(e, AL_EAXREVERB_REFLECTIONS_DELAY, std::clamp(r.reflectionsDelay, 0.0f, 0.3f));
        pEffectf(e, AL_EAXREVERB_LATE_REVERB_GAIN, std::clamp(r.lateGain, 0.0f, 10.0f));
        pEffectf(e, AL_EAXREVERB_LATE_REVERB_DELAY, std::clamp(r.lateDelay, 0.0f, 0.1f));
        pEffectf(e, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, std::clamp(r.airAbsorptionHF, 0.892f, 1.0f));
        pEffectf(e, AL_EAXREVERB_ECHO_TIME, std::clamp(r.echoTime, 0.075f, 0.25f));
        pEffectf(e, AL_EAXREVERB_ECHO_DEPTH, std::clamp(r.echoDepth, 0.0f, 1.0f));
        pEffectf(e, AL_EAXREVERB_HFREFERENCE, 5000.0f);
        pEffectf(e, AL_EAXREVERB_LFREFERENCE, 250.0f);
        // (EAX's frame has z ahead; given as the listener's own.)
        const glm::vec3 early = Pan(r.reflectionsPan), late = Pan(r.latePan);
        const ALfloat   ep[3] = {early.x, early.y, early.z}, lp[3] = {late.x, late.y, late.z};
        pEffectfv(e, AL_EAXREVERB_REFLECTIONS_PAN, ep);
        pEffectfv(e, AL_EAXREVERB_LATE_REVERB_PAN, lp);
    } else {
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
    }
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

bool AudioSystem::SetHrtf(HrtfMode mode) {
    if (!device_) return false;
    ALCdevice* dev = Device(device_);
    if (alcIsExtensionPresent(dev, "ALC_SOFT_HRTF") != ALC_TRUE) return false;
    const auto reset = DeviceProc<LPALCRESETDEVICESOFT>(dev, "alcResetDeviceSOFT");
    if (!reset) return false;
    std::vector<ALCint> attrs = {ALC_HRTF_SOFT, mode == HrtfMode::On ? ALC_TRUE : mode == HrtfMode::Off ? ALC_FALSE : ALC_DONT_CARE_SOFT};
    if (loopback_) {
        attrs.insert(attrs.end(), {ALC_FORMAT_CHANNELS_SOFT, ALC_STEREO_SOFT, ALC_FORMAT_TYPE_SOFT, ALC_FLOAT_SOFT, ALC_FREQUENCY, sampleRate_});
    }
    attrs.insert(attrs.end(), {ALC_MONO_SOURCES, std::max(static_cast<int>(voices_.size()), 1), ALC_MAX_AUXILIARY_SENDS, 1, 0});
    if (reset(dev, attrs.data()) != ALC_TRUE) {
        SE_AUDIO_WARN("Audio: the device would not reset for HRTF");
        return false;
    }
    SE_LOG_INFO("Audio: HRTF {}", HrtfActive() ? "on" : "off");
    return true;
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
        const glm::vec3 f = BandFilter(d.bands, d.lowpass);
        if (f.x < 0.999f || f.y < 0.999f || f.z < 0.999f) {
            pFilterf(v.filter, AL_BANDPASS_GAIN, f.x);
            pFilterf(v.filter, AL_BANDPASS_GAINLF, f.y);
            pFilterf(v.filter, AL_BANDPASS_GAINHF, f.z);
            alSourcei(s, AL_DIRECT_FILTER, static_cast<ALint>(v.filter));  // copies the filter's values
        } else {
            alSourcei(s, AL_DIRECT_FILTER, AL_FILTER_NULL);
        }
    }
    if (reverbSlot_ && v.send) {
        const float send = d.relative ? 0.0f : std::clamp(d.reverbSend, 0.0f, 1.0f);
        if (send > 0.0f) {
            const glm::vec3 f = BandFilter(d.sendBands, d.lowpass);
            pFilterf(v.send, AL_BANDPASS_GAIN, send * f.x);
            pFilterf(v.send, AL_BANDPASS_GAINLF, f.y);
            pFilterf(v.send, AL_BANDPASS_GAINHF, f.z);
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
