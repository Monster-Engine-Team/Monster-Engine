#pragma once

#include <array>

#include "engine/audio/AudioSystem.h"

namespace se {

/** @brief Describes one mono layer. A zero reference distance makes position a world-oriented offset from the listener. */
struct AmbientSource {
    const AudioClip* clip = nullptr;
    glm::vec3 position{0.0f};
    float gain = 1.0f;
    float pitch = 1.0f;
    float reference = 0.0f;
    float range = 60.0f;
    float send = 0.3f;
    unsigned bus = 0;
};

/** @brief Supplies transmission and apparent direction from the host's acoustic scene. */
class AmbientPropagation {
   public:
    struct Path {
        glm::vec3 position;
        glm::vec3 bands{1.0f};
    };
    virtual ~AmbientPropagation() = default;
    virtual Path Trace(const glm::vec3& source, const glm::vec3& listener) = 0;
};

/** @brief Blends persistent environmental loops and transient sources on the audio owner's thread.
 * Submit audible loops by stable nonzero key before each Update. Omitted loops fade out.
 * The caller keeps clips alive until Stop, which must precede destruction of the audio device.
 */
class AmbientMixer {
   public:
    struct Frame {
        glm::vec3 listener{0.0f};
        glm::vec3 transmission{1.0f};
        float gain = 1.0f;
        float pitch = 1.0f;
        std::array<float, 8> buses{1,1,1,1,1,1,1,1};
        AmbientPropagation* propagation = nullptr;
    };

    AmbientMixer() = default;
    AmbientMixer(const AmbientMixer&) = delete;
    AmbientMixer& operator=(const AmbientMixer&) = delete;
    ~AmbientMixer() { Stop(); }

    bool Loop(uint64_t key, const AmbientSource& source);
    bool Trigger(const AmbientSource& source);
    void Update(const Frame& frame, float seconds);
    void Stop();

   private:
    struct Voice {
        AmbientSource source;
        uint64_t key = 0;
        SoundId id = 0;
        bool submitted = false;
        float gain = 0.0f;
        float presence = 0.0f;
        float pitch = 0.0f;
        float refresh = 0.0f;
        glm::vec3 position{0.0f};
        glm::vec3 target{0.0f};
        glm::vec3 bands{1.0f};
        glm::vec3 sentBands{1.0f};
        glm::vec3 pathBands{1.0f};
    };
    bool Submit(uint64_t key, const AmbientSource& source);
    static void Mix(AudioSystem& audio, Voice& voice, const Frame& frame, float dt);
    static void Spatialize(Voice& voice, const Frame& frame, float dt);
    std::array<Voice, 20> voices_{};
};

}  // namespace se
