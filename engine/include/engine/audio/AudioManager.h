#pragma once

#include <cstddef>
#include <string>

#include "engine/audio/Audio.h"

namespace se {

// The clips in memory, by name. Every call needs the AudioSystem running; AudioSystem::Destroy
// clears them.
class AudioManager {
   public:
    // Reads a .wav or .ogg once; later calls with the same path return the same clip. `mono`: mixed
    // down to one channel so it can be placed in 3D. Null when the file cannot be read.
    static AudioClip* Load(const std::string& path, bool mono = true);
    // A clip made in code (a synthesized loop, say). Replaces one of the same name.
    static AudioClip* FromPcm(const std::string& name, const PcmData& pcm);
    static AudioClip* Get(const std::string& name);
    static void       Unload(const std::string& name);
    static void       Clear();
    static size_t     Count();
};

}  // namespace se
