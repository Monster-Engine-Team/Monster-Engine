#include "engine/audio/AudioEmitter.h"

#include <algorithm>

namespace se {

AudioEmitter::AudioEmitter(const AudioClip* clip) {
    desc_.clip = clip;
}

AudioEmitter::~AudioEmitter() {
    Stop();
}

void AudioEmitter::SetClip(const AudioClip* clip) {
    if (clip == desc_.clip) return;
    const bool was = IsPlaying();
    Stop();
    desc_.clip = clip;
    if (was) Play();
}

void AudioEmitter::SetPosition(const glm::vec3& position, const glm::vec3& velocity) {
    desc_.position = position, desc_.velocity = velocity;
    if (auto* audio = AudioSystem::GetAudioSystem()) audio->SetPosition(id_, position, velocity);
}

void AudioEmitter::SetVolume(float volume) {
    desc_.volume = std::max(0.0f, volume);
    if (auto* audio = AudioSystem::GetAudioSystem()) audio->SetVolume(id_, desc_.volume);
}

void AudioEmitter::SetPitch(float pitch) {
    desc_.pitch = pitch;
    if (auto* audio = AudioSystem::GetAudioSystem()) audio->SetPitch(id_, pitch);
}

void AudioEmitter::SetLowpass(float lowpass) {
    desc_.lowpass = lowpass;
    if (auto* audio = AudioSystem::GetAudioSystem()) audio->SetLowpass(id_, lowpass);
}

void AudioEmitter::SetRadius(float radius) {
    desc_.maxDistance       = std::max(0.01f, radius);
    desc_.referenceDistance = desc_.maxDistance * 0.2f;
}

void AudioEmitter::Play() {
    auto* audio = AudioSystem::GetAudioSystem();
    if (!audio || !desc_.clip) return;
    if (audio->IsPlaying(id_)) return;
    id_ = audio->Play(desc_);
}

void AudioEmitter::Stop() {
    if (auto* audio = AudioSystem::GetAudioSystem()) audio->Stop(id_);
    id_ = 0;
}

bool AudioEmitter::IsPlaying() const {
    const auto* audio = AudioSystem::GetAudioSystem();
    return audio && id_ != 0 && audio->IsPlaying(id_);
}

}  // namespace se
