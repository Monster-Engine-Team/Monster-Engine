#include "engine/audio/AudioManager.h"

#include <memory>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/audio/AudioSystem.h"

namespace se {

namespace {

std::unordered_map<std::string, std::unique_ptr<AudioClip>>& Clips() {
    static std::unordered_map<std::string, std::unique_ptr<AudioClip>> clips;
    return clips;
}

}  // namespace

AudioClip* AudioManager::Load(const std::string& path, bool mono) {
    if (AudioClip* have = Get(path)) return have;
    if (!AudioSystem::GetAudioSystem()) return nullptr;
    PcmData     pcm;
    std::string why;
    if (!DecodeSoundFile(path, pcm, &why)) {
        if (Logger()) SE_LOG_WARN("Audio: cannot read '{}': {}", path, why);
        return nullptr;
    }
    if (mono || pcm.channels > 2) MixToMono(pcm);
    return FromPcm(path, pcm);
}

AudioClip* AudioManager::FromPcm(const std::string& name, const PcmData& pcm) {
    if (!AudioSystem::GetAudioSystem()) return nullptr;
    auto clip = std::make_unique<AudioClip>();
    if (!clip->Upload(name, pcm)) {
        if (Logger()) SE_LOG_WARN("Audio: '{}' could not be put in a buffer", name);
        return nullptr;
    }
    auto& slot = Clips()[name];
    slot       = std::move(clip);
    return slot.get();
}

AudioClip* AudioManager::Get(const std::string& name) {
    auto it = Clips().find(name);
    return it != Clips().end() ? it->second.get() : nullptr;
}

void AudioManager::Unload(const std::string& name) {
    Clips().erase(name);
}

void AudioManager::Clear() {
    Clips().clear();
}

size_t AudioManager::Count() {
    return Clips().size();
}

}  // namespace se
