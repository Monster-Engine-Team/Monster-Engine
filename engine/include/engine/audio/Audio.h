#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace se {

// Decoded sound: signed 16-bit samples, channels interleaved.
struct PcmData {
    std::vector<int16_t> samples;
    int                  channels   = 0;
    int                  sampleRate = 0;

    size_t Frames() const {
        return channels > 0 ? samples.size() / static_cast<size_t>(channels) : 0;
    }
    float Seconds() const {
        return sampleRate > 0 ? static_cast<float>(Frames()) / static_cast<float>(sampleRate) : 0.0f;
    }
};

// Reads a RIFF/WAVE image: integer PCM of 8, 16, 24 or 32 bits or 32-bit float, any number of
// channels, plain or WAVE_FORMAT_EXTENSIBLE. Anything else returns false and says why in `error`.
bool DecodeWav(const uint8_t* bytes, size_t size, PcmData& out, std::string* error = nullptr);
bool DecodeWavFile(const std::string& path, PcmData& out, std::string* error = nullptr);

// Reads an Ogg Vorbis image: about a tenth of the same sound as WAV, for music and long sounds.
bool DecodeOgg(const uint8_t* bytes, size_t size, PcmData& out, std::string* error = nullptr);

// Either of them, told apart by the first bytes, not by the file's name.
bool DecodeSound(const uint8_t* bytes, size_t size, PcmData& out, std::string* error = nullptr);
bool DecodeSoundFile(const std::string& path, PcmData& out, std::string* error = nullptr);

// Averages the channels into one. OpenAL places only one-channel sounds in 3D; a stereo clip plays
// as it was recorded, wherever its source is.
void MixToMono(PcmData& pcm);

// A sound held in an OpenAL buffer (made and owned by AudioManager).
class AudioClip {
   public:
    AudioClip() = default;
    ~AudioClip();
    AudioClip(const AudioClip&)            = delete;
    AudioClip& operator=(const AudioClip&) = delete;

    // Copies `pcm` into a new buffer. Needs the AudioSystem running.
    bool Upload(const std::string& name, const PcmData& pcm);
    void Release();

    uint32_t Buffer() const {
        return buffer_;
    }
    const std::string& Name() const {
        return name_;
    }
    int Channels() const {
        return channels_;
    }
    int SampleRate() const {
        return sampleRate_;
    }
    size_t Frames() const {
        return frames_;
    }
    // Seconds at pitch 1.
    float Length() const {
        return sampleRate_ > 0 ? static_cast<float>(frames_) / static_cast<float>(sampleRate_) : 0.0f;
    }

   private:
    std::string name_;
    uint32_t    buffer_     = 0;
    int         channels_   = 0;
    int         sampleRate_ = 0;
    size_t      frames_     = 0;
};

}  // namespace se
