#include "DevTools.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <glad/glad.h>

namespace SwordDuel {

namespace {

std::string Env(const char* name) {
    char*  value = nullptr;
    size_t len   = 0;
    if (_dupenv_s(&value, &len, name) != 0 || !value) return {};
    std::string out(value);
    std::free(value);
    return out;
}

// Parses a float from an environment value; empty or malformed values give the fallback.
float ParseFloat(const std::string& text, float fallback) {
    if (text.empty()) return fallback;
    char* end   = nullptr;
    float value = std::strtof(text.c_str(), &end);
    return end != text.c_str() ? value : fallback;
}

uint32_t Crc32(const uint8_t* data, size_t len, uint32_t crc = 0xFFFFFFFFu) {
    static uint32_t table[256];
    static bool     ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

void PutU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t(v >> 24));
    out.push_back(uint8_t(v >> 16));
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}

void Chunk(std::ofstream& file, const char* type, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> buf;
    PutU32(buf, static_cast<uint32_t>(data.size()));
    buf.insert(buf.end(), type, type + 4);
    buf.insert(buf.end(), data.begin(), data.end());
    uint32_t crc = Crc32(buf.data() + 4, buf.size() - 4) ^ 0xFFFFFFFFu;
    PutU32(buf, crc);
    file.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

}  // namespace

DevOptions DevOptions::FromEnvironment() {
    DevOptions o;
    o.autoplay   = Env("SWORD_DUEL_AUTOPLAY") == "1";
    o.script     = Env("SWORD_DUEL_SCRIPT") == "1";
    o.captureDir = Env("SWORD_DUEL_CAPTURE");
    std::stringstream times(Env("SWORD_DUEL_CAPTURE_TIMES"));
    std::string       item;
    while (std::getline(times, item, ',')) {
        float t = ParseFloat(item, -1.0f);
        if (t >= 0.0f) o.captureTimes.push_back(t);
    }
    o.quitAt      = ParseFloat(Env("SWORD_DUEL_QUIT_AT"), -1.0f);
    o.timeScale   = ParseFloat(Env("SWORD_DUEL_TIMESCALE"), 1.0f);
    o.enemyHealth = ParseFloat(Env("SWORD_DUEL_ENEMY_HP"), -1.0f);
    o.camera = Env("SWORD_DUEL_CAMERA");
    return o;
}

bool SaveFrontBufferPng(const std::string& path, int width, int height) {
    GLint viewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[2] > 0 && viewport[3] > 0) {
        width  = viewport[2];
        height = viewport[3];
    }
    if (width <= 0 || height <= 0) return false;
    std::vector<uint8_t> pixels(size_t(width) * height * 3);
    glReadBuffer(GL_FRONT);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glReadBuffer(GL_BACK);

    // Scanlines top to bottom, each with filter byte 0.
    std::vector<uint8_t> raw;
    raw.reserve((size_t(width) * 3 + 1) * height);
    for (int y = height - 1; y >= 0; --y) {
        raw.push_back(0);
        const uint8_t* row = pixels.data() + size_t(y) * width * 3;
        raw.insert(raw.end(), row, row + size_t(width) * 3);
    }

    // zlib stream made of stored (uncompressed) deflate blocks.
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t             a = 1, b = 0;
    for (uint8_t v : raw) {
        a = (a + v) % 65521u;
        b = (b + a) % 65521u;
    }
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t   len  = std::min<size_t>(65535, raw.size() - pos);
        bool     last = pos + len == raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(uint8_t(len & 0xFF));
        z.push_back(uint8_t(len >> 8));
        z.push_back(uint8_t(~len & 0xFF));
        z.push_back(uint8_t((~len >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + len);
        pos += len;
    }
    PutU32(z, (b << 16) | a);

    std::ofstream file(path, std::ios::binary);
    if (!file) return false;
    const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    file.write(reinterpret_cast<const char*>(signature), 8);
    std::vector<uint8_t> ihdr;
    PutU32(ihdr, static_cast<uint32_t>(width));
    PutU32(ihdr, static_cast<uint32_t>(height));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    Chunk(file, "IHDR", ihdr);
    Chunk(file, "IDAT", z);
    Chunk(file, "IEND", {});
    return true;
}

}  // namespace SwordDuel
