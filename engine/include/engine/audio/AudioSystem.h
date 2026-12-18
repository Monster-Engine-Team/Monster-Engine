#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se {

class AudioClip;

using SoundId = uint32_t;  // 0: no sound

// One sound to play. Positions are in world metres unless `relative`.
struct SoundDesc {
    const AudioClip* clip = nullptr;
    glm::vec3        position{0.0f};
    glm::vec3        velocity{0.0f};  // for Doppler (with the listener's)
    float            volume  = 1.0f;
    float            pitch   = 1.0f;
    // How much of the treble gets through (EFX low-pass gain at high frequencies): 1 all of it, 0
    // none. Distance, walls and water dull a sound this way.
    float lowpass = 1.0f;
    // What the way to the ear leaves of the low (250 Hz), middle (1 kHz) and high (5 kHz) bands
    // (amplitude, 0..1; se::acoustics): the air, a wall it comes through, an edge it bends round.
    // On top of `volume` and `lowpass`. One EFX filter shapes them: two shelves, the gain given
    // being the gain at 250 Hz and at 5 kHz; past them OpenAL Soft's shelves go on down to the
    // square of it (an octave out), as air and walls take more the further from the middle. The
    // middle lower than both ends only as far as the ends allow (BandFilter).
    glm::vec3 bands{1.0f};
    glm::vec3 sendBands{1.0f};  // the same for what it sends to the reverberation
    float delay   = 0.0f;  // seconds before it starts (sound travelling, a timed effect)
    bool  loop    = false;
    // Relative to the listener: {0,0,0} is inside the head (music, interface sounds).
    bool relative = false;
    // True: OpenAL lowers it with distance (inverse distance, clamped). False: `volume` already
    // says how loud it arrives and the position only places it left, right, in front or behind.
    bool  attenuate         = true;
    float referenceDistance = 1.0f;    // full volume this near
    float maxDistance       = 100.0f;  // no quieter beyond this
    float rolloff           = 1.0f;
    // Higher wins a voice when all are busy; between equals, the louder at the listener wins.
    int priority = 0;
    // How much of it reaches the reverberation of the space the listener is in (SetReverb): 1 a
    // sound in that space, less one heard from outside it through a wall, 0 none (music, interface).
    // Dulled by `lowpass` like the direct sound.
    float reverbSend = 1.0f;
};

// The reverberation of the space the listener is in (EFX reverb on an auxiliary send): a small
// room rings briefly and close, a hall long, the open air hardly at all. The values are the EFX
// reverb's own; the game measures the space and fills them in.
struct ReverbDesc {
    float gain             = 0.0f;    // level of the reverberation, 0..1 (0: none: the open air)
    float decayTime        = 1.49f;   // s for the late reverberation to fall 60 dB, 0.1..20
    float decayHFRatio     = 0.83f;   // the treble's decay time against that, 0.1..2
    float gainHF           = 0.89f;   // the room's treble, 0..1 (soft furnishings take it)
    float density          = 1.0f;    // 0..1
    float diffusion        = 1.0f;    // 0..1
    float reflectionsGain  = 0.05f;   // early reflections, 0..3.16
    float reflectionsDelay = 0.007f;  // s after the sound, 0..0.3
    float lateGain         = 1.26f;   // late reverberation, 0..10
    float lateDelay        = 0.011f;  // s after the early reflections, 0..0.1
    float airAbsorptionHF  = 0.994f;  // per metre, 0.892..1
    // EAX reverb (where OpenAL has it; else these are not heard): the bass, and where the
    // reverberation comes from.
    float     gainLF       = 1.0f;   // the room's bass, 0..1
    float     decayLFRatio = 1.0f;   // the bass's decay time against decayTime, 0.1..2
    // Where the early reflections and the late reverberation come from, in the listener's frame
    // (x right, y up, z ahead); the length is how much from there (0 all round, 1 all from there).
    glm::vec3 reflectionsPan{0.0f};
    glm::vec3 latePan{0.0f};
    float     echoTime  = 0.25f;  // s, 0.075..0.25: a distinct echo in the reverberation (a facade)
    float     echoDepth = 0.0f;   // 0..1
};

enum class HrtfMode { Auto, On, Off };

struct AudioOptions {
    int      voices = 64;              // sounds at once
    HrtfMode hrtf   = HrtfMode::Auto;  // Auto: OpenAL Soft decides (on for headphones)
    // Mix into memory with Render() instead of a sound card: for tests, and for recording.
    bool  loopback      = false;
    int   loopbackRate  = 48000;
    float speedOfSound  = 343.3f;
    float dopplerFactor = 1.0f;
};

struct AudioStats {
    int voices  = 0;  // sources made
    int playing = 0;  // sounding now
    int waiting = 0;  // in their delay
    int started = 0;  // since Initialise
    int dropped = 0;  // never played: every voice held something more important
    int stolen  = 0;  // cut short for something more important
};

/**
 * 3D sound on OpenAL Soft: a fixed set of voices, a listener, sounds placed in the world.
 *
 * A sound can start later (its delay), be dulled (low-pass), play higher or lower (pitch), move
 * (position and velocity, with Doppler) and loop. When all voices are busy, the least important
 * sound gives its voice up: lowest priority first, then the quietest at the listener.
 */
class AudioSystem {
   public:
    // False with no device (or no OpenAL32.dll beside the program): the program runs silent.
    static bool         Initialise(const AudioOptions& options = {});
    static void         Destroy();
    static AudioSystem* GetAudioSystem();  // null unless initialised

    void      SetListener(const glm::vec3& position, const glm::vec3& forward,
                          const glm::vec3& up       = glm::vec3(0.0f, 1.0f, 0.0f),
                          const glm::vec3& velocity = glm::vec3(0.0f));
    glm::vec3 GetListenerPosition() const {
        return listenerPosition_;
    }

    SoundId Play(const SoundDesc& desc);
    bool    IsPlaying(SoundId id) const;  // also while waiting for its delay
    void    Stop(SoundId id);
    void    SetPosition(SoundId id, const glm::vec3& position, const glm::vec3& velocity = glm::vec3(0.0f));
    void    SetVolume(SoundId id, float volume);
    void    SetPitch(SoundId id, float pitch);
    void    SetLowpass(SoundId id, float lowpass);
    void    SetBands(SoundId id, const glm::vec3& bands, const glm::vec3& sendBands);
    // The one EFX filter for a voice's `bands` (and `lowpass` on the high): its gain, gain under
    // 250 Hz and gain over 5 kHz, each 0..1. Where the low is over the middle (through a wall, round
    // a corner), the gain is the geometric mean of the two: each off by the same dB.
    static glm::vec3 BandFilter(const glm::vec3& bands, float lowpass = 1.0f);
    // Stops every sound of `clip` (playing or waiting); a clip calls this before freeing its buffer.
    void StopClip(const AudioClip* clip);
    void StopAll();

    // Starts what has waited long enough and frees the voices of what has finished.
    void Update(float dtSeconds);

    void  SetMasterVolume(float volume);  // 0..1
    float GetMasterVolume() const {
        return masterVolume_;
    }
    void SetMuted(bool muted);
    // The listener's space. Can be set every frame: the reverberation moves towards it over a
    // quarter of a second (Update), and is sent to OpenAL only when it has moved by a few percent
    // (each change rebuilds the reverb's delay lines: sent every frame, they are heard as a
    // flutter). The first set, and `now`, take it at once.
    void              SetReverb(const ReverbDesc& reverb, bool now = false);
    const ReverbDesc& GetReverb() const {
        return reverb_;
    }
    const ReverbDesc& GetReverbTarget() const {
        return reverbTarget_;
    }
    int ReverbSends() const {
        return reverbSends_;  // times sent to OpenAL since Initialise
    }
    bool ReverbAvailable() const {
        return reverbSlot_ != 0;
    }
    bool EaxReverb() const {
        return eax_;
    }
    bool IsMuted() const {
        return muted_;
    }

    AudioStats Stats() const;
    bool       HrtfActive() const;
    // Headphone 3D (HRTF) switched while running, nothing that plays or is loaded lost (the device
    // reset of ALC_SOFT_HRTF). Auto leaves it to OpenAL Soft, which keeps it for devices that say
    // they are headphones (a headset can say it is speakers). False where the device cannot.
    bool       SetHrtf(HrtfMode mode);
    bool       LowpassAvailable() const {
        return efx_;
    }
    bool IsLoopback() const {
        return loopback_;
    }
    int SampleRate() const {
        return sampleRate_;
    }
    const std::string& DeviceName() const {
        return deviceName_;
    }

    // Loopback only: mixes the next `frames` stereo frames (interleaved float, left then right).
    bool Render(float* out, int frames);

   private:
    struct Voice {
        uint32_t  source = 0;
        uint32_t  filter = 0;
        uint32_t  send   = 0;  // the filter on its way to the reverberation
        SoundId   id     = 0;
        SoundDesc desc;
        bool      busy = false;
    };
    struct Waiting {
        SoundId   id = 0;
        SoundDesc desc;
        float     in = 0.0f;
    };

    AudioSystem() = default;
    ~AudioSystem();
    bool Open(const AudioOptions& options);
    void Close();

    bool         Start(SoundId id, const SoundDesc& desc);
    void         Apply(Voice& v);
    void         Free(Voice& v);
    bool         Sounding(const Voice& v) const;
    float        Audibility(const SoundDesc& desc) const;
    Voice*       Find(SoundId id);
    const Voice* Find(SoundId id) const;

    static AudioSystem* instance_;

    void*       device_  = nullptr;  // ALCdevice
    void*       context_ = nullptr;  // ALCcontext
    std::string deviceName_;
    bool        loopback_   = false;
    bool        efx_        = false;
    uint32_t    reverbEffect_ = 0, reverbSlot_ = 0;
    bool        eax_ = false;  // the effect is an EAX reverb
    ReverbDesc  reverb_;        // as sent
    ReverbDesc  reverbTarget_;  // as asked
    ReverbDesc  reverbNow_;     // on its way from one to the other
    bool        reverbSet_ = false;
    int         reverbSends_ = 0;
    void        SendReverb(const ReverbDesc& r);
    void        EaseReverb(float dt);
    int         sampleRate_ = 0;

    std::vector<Voice>   voices_;
    std::vector<Waiting> waiting_;
    SoundId              nextId_ = 1;

    glm::vec3 listenerPosition_{0.0f};
    float     masterVolume_ = 1.0f;
    bool      muted_        = false;

    int started_ = 0, dropped_ = 0, stolen_ = 0;
};

}  // namespace se
