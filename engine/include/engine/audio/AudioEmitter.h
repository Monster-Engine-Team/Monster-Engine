#pragma once

#include "engine/audio/AudioSystem.h"

namespace se {

// A sound that stays with something: an engine, a radio, a fire. Holds its settings, keeps its
// voice while playing and stops when destroyed.
class AudioEmitter {
   public:
    AudioEmitter() = default;
    explicit AudioEmitter(const AudioClip* clip);
    ~AudioEmitter();
    AudioEmitter(const AudioEmitter&)            = delete;
    AudioEmitter& operator=(const AudioEmitter&) = delete;

    void SetClip(const AudioClip* clip);
    void SetPosition(const glm::vec3& position, const glm::vec3& velocity = glm::vec3(0.0f));
    void SetVolume(float volume);
    void SetPitch(float pitch);
    void SetLowpass(float lowpass);
    void SetLooping(bool loop) {
        desc_.loop = loop;
    }
    // Full volume within radius/5, quieter out to `radius`.
    void SetRadius(float radius);
    void SetPriority(int priority) {
        desc_.priority = priority;
    }

    void Play();
    void Stop();
    bool IsPlaying() const;

    const SoundDesc& Desc() const {
        return desc_;
    }

   private:
    SoundDesc desc_{};
    SoundId   id_ = 0;
};

}  // namespace se
