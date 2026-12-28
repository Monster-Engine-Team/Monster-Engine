#include "engine/audio/Audio.h"

#include <AL/al.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>

#include "engine/audio/AudioSystem.h"

#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

namespace se {

namespace {

uint32_t U16(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}
uint32_t U32(const uint8_t* p) {
    return U16(p) | (U16(p + 2) << 16);
}
bool Fail(std::string* error, const char* why) {
    if (error) *error = why;
    return false;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& bytes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

constexpr uint32_t kFormatPcm        = 1;
constexpr uint32_t kFormatFloat      = 3;
constexpr uint32_t kFormatExtensible = 0xFFFE;

}  // namespace

bool DecodeWav(const uint8_t* bytes, size_t size, PcmData& out, std::string* error) {
    out = PcmData{};
    if (!bytes || size < 12 || std::memcmp(bytes, "RIFF", 4) != 0 || std::memcmp(bytes + 8, "WAVE", 4) != 0) {
        return Fail(error, "not a RIFF/WAVE file");
    }
    uint32_t format = 0, channels = 0, rate = 0, bits = 0;
    const uint8_t* data = nullptr;
    size_t         dataBytes = 0;
    for (size_t at = 12; at + 8 <= size;) {
        const uint8_t* chunk = bytes + at;
        const size_t   len   = U32(chunk + 4);
        const size_t   body  = std::min(len, size - (at + 8));
        if (std::memcmp(chunk, "fmt ", 4) == 0 && body >= 16) {
            format = U16(chunk + 8), channels = U16(chunk + 10), rate = U32(chunk + 12), bits = U16(chunk + 22);
            // The long form keeps the real format in the first two bytes of its sub-format GUID.
            if (format == kFormatExtensible && body >= 40) format = U16(chunk + 32);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data = chunk + 8, dataBytes = body;
        }
        at += 8 + len + (len & 1);
    }
    if (format == 0) return Fail(error, "no fmt chunk");
    if (!data) return Fail(error, "no data chunk");
    if (channels == 0 || channels > 16) return Fail(error, "bad channel count");
    if (rate < 1000 || rate > 384000) return Fail(error, "bad sample rate");
    const bool isFloat = format == kFormatFloat && bits == 32;
    const bool isInt   = format == kFormatPcm && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    if (!isFloat && !isInt) return Fail(error, "unsupported sample format (PCM 8/16/24/32 or float 32 only)");

    const size_t step    = bits / 8;
    const size_t count   = dataBytes / step;
    const size_t frames  = count / channels;
    out.channels         = static_cast<int>(channels);
    out.sampleRate       = static_cast<int>(rate);
    out.samples.resize(frames * channels);
    for (size_t i = 0; i < out.samples.size(); ++i) {
        const uint8_t* p = data + i * step;
        int32_t        v = 0;
        if (isFloat) {
            float f;
            std::memcpy(&f, p, 4);
            v = static_cast<int32_t>(std::lround(std::clamp(f, -1.0f, 1.0f) * 32767.0f));
        } else if (bits == 8) {
            v = (static_cast<int32_t>(p[0]) - 128) << 8;  // 8-bit WAV is unsigned
        } else if (bits == 16) {
            v = static_cast<int16_t>(U16(p));
        } else if (bits == 24) {
            v = static_cast<int32_t>((U32(p) & 0xFFFFFFu) << 8) >> 16;
        } else {
            v = static_cast<int32_t>(U32(p)) >> 16;
        }
        out.samples[i] = static_cast<int16_t>(std::clamp(v, -32768, 32767));
    }
    if (frames == 0) return Fail(error, "no samples");
    return true;
}

bool DecodeWavFile(const std::string& path, PcmData& out, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!ReadFile(path, bytes)) return Fail(error, "cannot open file");
    return DecodeWav(bytes.data(), bytes.size(), out, error);
}

bool DecodeOgg(const uint8_t* bytes, size_t size, PcmData& out, std::string* error) {
    out = PcmData{};
    if (!bytes || size < 4 || std::memcmp(bytes, "OggS", 4) != 0)
        return Fail(error, "not an Ogg file");
    if (size > static_cast<size_t>(std::numeric_limits<int>::max()))
        return Fail(error, "too large");
    int                                                      why = 0;
    std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> ogg(
        stb_vorbis_open_memory(bytes, static_cast<int>(size), &why, nullptr), &stb_vorbis_close);
    if (!ogg)
        return Fail(error, "not Ogg Vorbis (Opus and FLAC in an .ogg are not read), or damaged");
    const stb_vorbis_info info = stb_vorbis_get_info(ogg.get());
    if (info.channels < 1 || info.sample_rate < 1000 || info.sample_rate > 384000)
        return Fail(error, "bad format");
    out.channels   = info.channels;
    out.sampleRate = static_cast<int>(info.sample_rate);

    // The samples are added as they come: the length a damaged file gives cannot be trusted.
    std::vector<int16_t> block(static_cast<size_t>(info.channels) * 4096);
    while (const int frames = stb_vorbis_get_samples_short_interleaved(
               ogg.get(), info.channels, block.data(), static_cast<int>(block.size()))) {
        out.samples.insert(out.samples.end(), block.begin(),
                           block.begin() + static_cast<ptrdiff_t>(frames) * info.channels);
    }
    if (out.samples.empty()) return Fail(error, "no samples");
    return true;
}

bool DecodeSound(const uint8_t* bytes, size_t size, PcmData& out, std::string* error) {
    if (bytes && size >= 4 && std::memcmp(bytes, "OggS", 4) == 0)
        return DecodeOgg(bytes, size, out, error);
    if (bytes && size >= 4 && std::memcmp(bytes, "RIFF", 4) == 0)
        return DecodeWav(bytes, size, out, error);
    out = PcmData{};
    return Fail(error, "neither WAV nor Ogg Vorbis");
}

bool DecodeSoundFile(const std::string& path, PcmData& out, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!ReadFile(path, bytes)) return Fail(error, "cannot open file");
    return DecodeSound(bytes.data(), bytes.size(), out, error);
}

void MixToMono(PcmData& pcm) {
    if (pcm.channels <= 1) return;
    const size_t         frames = pcm.Frames();
    std::vector<int16_t> mono(frames);
    for (size_t i = 0; i < frames; ++i) {
        int32_t sum = 0;
        for (int c = 0; c < pcm.channels; ++c) sum += pcm.samples[i * static_cast<size_t>(pcm.channels) + static_cast<size_t>(c)];
        mono[i] = static_cast<int16_t>(sum / pcm.channels);
    }
    pcm.samples  = std::move(mono);
    pcm.channels = 1;
}

AudioClip::~AudioClip() {
    Release();
}

bool AudioClip::Upload(const std::string& name, const PcmData& pcm) {
    Release();
    if (!AudioSystem::GetAudioSystem() || pcm.Frames() == 0 || pcm.sampleRate <= 0) return false;
    if (pcm.channels != 1 && pcm.channels != 2) return false;  // OpenAL takes mono or stereo
    alGetError();
    ALuint buffer = 0;
    alGenBuffers(1, &buffer);
    if (alGetError() != AL_NO_ERROR) return false;
    alBufferData(buffer, pcm.channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16, pcm.samples.data(),
                 static_cast<ALsizei>(pcm.samples.size() * sizeof(int16_t)), pcm.sampleRate);
    if (alGetError() != AL_NO_ERROR) {
        alDeleteBuffers(1, &buffer);
        return false;
    }
    name_       = name;
    buffer_     = buffer;
    channels_   = pcm.channels;
    sampleRate_ = pcm.sampleRate;
    frames_     = pcm.Frames();
    return true;
}

void AudioClip::Release() {
    if (auto* audio = AudioSystem::GetAudioSystem(); buffer_ && audio) {
        audio->StopClip(this);  // a buffer still on a source cannot be deleted
        ALuint b = buffer_;
        alDeleteBuffers(1, &b);
    }
    buffer_ = 0, channels_ = 0, sampleRate_ = 0, frames_ = 0;
}

}  // namespace se
