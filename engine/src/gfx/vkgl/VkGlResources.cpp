// Textures, samplers, buffers and pixel conversions for the GL-on-Vulkan backend.
#if SE_HAS_VULKAN
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "VkGlCore.h"
#include "engine/Log.h"
#include "engine/perf/FrameLog.h"

namespace se::vkgl {

// --- formats -------------------------------------------------------------------------------------

namespace {

// 24-bit depth is optional in Vulkan, and AMD's drivers have none of it. SE_VK_NO_D24=1 takes the
// same road on a device that has it.
bool HasDepth24(VkFormat f) {
    static const bool off = [] {
        const char* e = std::getenv("SE_VK_NO_D24");
        return e && e[0] == '1';
    }();
    static bool has[2] = {}, asked[2] = {};
    const int   i = f == VK_FORMAT_D24_UNORM_S8_UINT ? 1 : 0;
    if (!asked[i]) {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(g->phys, f, &p);
        asked[i] = true;
        has[i]   = !off && (p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
                   (p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
        if (!has[i]) SE_LOG_WARN("[vkgl] no {} on this device: 32-bit float depth in its place", i ? "D24S8" : "D24");
    }
    return has[i];
}

}  // namespace

FormatInfo FormatFor(GLenum f) {
    constexpr VkImageAspectFlags C = VK_IMAGE_ASPECT_COLOR_BIT, D = VK_IMAGE_ASPECT_DEPTH_BIT,
                                 S = VK_IMAGE_ASPECT_STENCIL_BIT;
    switch (f) {
        case GL_RGBA8: case GL_RGBA: case GL_RGB8: case GL_RGB: return {VK_FORMAT_R8G8B8A8_UNORM, 4, C, false, false, 4, 0};
        case GL_SRGB8_ALPHA8: case GL_SRGB8: return {VK_FORMAT_R8G8B8A8_SRGB, 4, C, false, false, 4, 0};
        case GL_RG8: case GL_RG: return {VK_FORMAT_R8G8_UNORM, 2, C, false, false, 2, 0};
        case GL_R8: case GL_RED: return {VK_FORMAT_R8_UNORM, 1, C, false, false, 1, 0};
        case GL_R16: return {VK_FORMAT_R16_UNORM, 2, C, false, false, 1, 0};
        case GL_RG16: return {VK_FORMAT_R16G16_UNORM, 4, C, false, false, 2, 0};
        case GL_RGBA16: return {VK_FORMAT_R16G16B16A16_UNORM, 8, C, false, false, 4, 0};
        case GL_RGBA16F: case GL_RGB16F: return {VK_FORMAT_R16G16B16A16_SFLOAT, 8, C, false, false, 4, 0};
        case GL_RGBA32F: case GL_RGB32F: return {VK_FORMAT_R32G32B32A32_SFLOAT, 16, C, false, false, 4, 0};
        case GL_RG16F: return {VK_FORMAT_R16G16_SFLOAT, 4, C, false, false, 2, 0};
        case GL_RG32F: return {VK_FORMAT_R32G32_SFLOAT, 8, C, false, false, 2, 0};
        case GL_R16F: return {VK_FORMAT_R16_SFLOAT, 2, C, false, false, 1, 0};
        case GL_R32F: return {VK_FORMAT_R32_SFLOAT, 4, C, false, false, 1, 0};
        case GL_R11F_G11F_B10F: return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, C, false, false, 3, 0};
        case GL_RGB10_A2: return {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, C, false, false, 4, 0};
        case GL_R8UI: return {VK_FORMAT_R8_UINT, 1, C, false, false, 1, 2};
        case GL_R16UI: return {VK_FORMAT_R16_UINT, 2, C, false, false, 1, 2};
        case GL_R32UI: return {VK_FORMAT_R32_UINT, 4, C, false, false, 1, 2};
        case GL_RG32UI: return {VK_FORMAT_R32G32_UINT, 8, C, false, false, 2, 2};
        case GL_RGBA32UI: return {VK_FORMAT_R32G32B32A32_UINT, 16, C, false, false, 4, 2};
        case GL_RGBA8UI: return {VK_FORMAT_R8G8B8A8_UINT, 4, C, false, false, 4, 2};
        case GL_R32I: return {VK_FORMAT_R32_SINT, 4, C, false, false, 1, 1};
        case GL_DEPTH_COMPONENT16: return {VK_FORMAT_D16_UNORM, 2, D, true, false, 1, 0};
        case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT:
            if (!HasDepth24(VK_FORMAT_X8_D24_UNORM_PACK32)) return {VK_FORMAT_D32_SFLOAT, 4, D, true, false, 1, 0};
            return {VK_FORMAT_X8_D24_UNORM_PACK32, 4, D, true, false, 1, 0};
        case GL_DEPTH_COMPONENT32F: case GL_DEPTH_COMPONENT32: return {VK_FORMAT_D32_SFLOAT, 4, D, true, false, 1, 0};
        case GL_DEPTH24_STENCIL8: case GL_DEPTH_STENCIL:
            // 4 bytes a texel: only the depth aspect is ever copied out, a float.
            if (!HasDepth24(VK_FORMAT_D24_UNORM_S8_UINT)) return {VK_FORMAT_D32_SFLOAT_S8_UINT, 4, D | S, true, true, 2, 0};
            return {VK_FORMAT_D24_UNORM_S8_UINT, 4, D | S, true, true, 2, 0};
        case GL_DEPTH32F_STENCIL8: return {VK_FORMAT_D32_SFLOAT_S8_UINT, 8, D | S, true, true, 2, 0};
        case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: return {VK_FORMAT_BC1_RGB_UNORM_BLOCK, 0, C, false, false, 3, 0, 8};
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 0, C, false, false, 4, 0, 8};
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return {VK_FORMAT_BC2_UNORM_BLOCK, 0, C, false, false, 4, 0, 16};
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return {VK_FORMAT_BC3_UNORM_BLOCK, 0, C, false, false, 4, 0, 16};
        case GL_COMPRESSED_RED_RGTC1: return {VK_FORMAT_BC4_UNORM_BLOCK, 0, C, false, false, 1, 0, 8};
        case GL_COMPRESSED_RG_RGTC2: return {VK_FORMAT_BC5_UNORM_BLOCK, 0, C, false, false, 2, 0, 16};
        case GL_COMPRESSED_RGBA_BPTC_UNORM: return {VK_FORMAT_BC7_UNORM_BLOCK, 0, C, false, false, 4, 0, 16};
        default: return {};
    }
}

namespace {

VkFormatFeatureFlags Features(VkFormat f) {
    static std::unordered_map<int, VkFormatFeatureFlags> cache;
    auto it = cache.find(static_cast<int>(f));
    if (it != cache.end()) return it->second;
    VkFormatProperties p{};
    vkGetPhysicalDeviceFormatProperties(g->phys, f, &p);
    return cache[static_cast<int>(f)] = p.optimalTilingFeatures;
}

int Components(GLenum format) {
    switch (format) {
        case GL_RED: case GL_RED_INTEGER: case GL_DEPTH_COMPONENT: case GL_STENCIL_INDEX: return 1;
        case GL_RG: case GL_RG_INTEGER: case GL_DEPTH_STENCIL: return 2;
        case GL_RGB: case GL_BGR: case GL_RGB_INTEGER: return 3;
        default: return 4;
    }
}

int TypeBytes(GLenum type) {
    switch (type) {
        case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
        case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2;
        default: return 4;
    }
}

// Bytes of one pixel of client memory in (format, type).
int ClientPixelBytes(GLenum format, GLenum type) {
    if (type == GL_UNSIGNED_INT_24_8 || type == GL_UNSIGNED_INT_10F_11F_11F_REV || type == GL_UNSIGNED_INT_2_10_10_10_REV)
        return 4;
    if (type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV) return 8;
    return Components(format) * TypeBytes(type);
}

bool IsIntegerFormat(GLenum format) {
    return format == GL_RED_INTEGER || format == GL_RG_INTEGER || format == GL_RGB_INTEGER || format == GL_RGBA_INTEGER;
}

uint32_t PackUFloat(float v, int mantissaBits) {  // 11- or 10-bit unsigned float
    if (!(v > 0.0f)) return 0;
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    int      exp  = static_cast<int>((bits >> 23) & 0xFF) - 127 + 15;
    uint32_t mant = bits & 0x7FFFFF;
    if (exp >= 31) return (31u << mantissaBits) | ((1u << mantissaBits) - 1);  // clamp to max finite
    if (exp <= 0) {
        if (exp < -mantissaBits) return 0;
        mant |= 0x800000;
        return (mant >> (24 - mantissaBits - exp)) & ((1u << mantissaBits) - 1);
    }
    return (static_cast<uint32_t>(exp) << mantissaBits) | (mant >> (23 - mantissaBits));
}

float UnpackUFloat(uint32_t v, int mantissaBits) {
    const uint32_t exp = v >> mantissaBits, mant = v & ((1u << mantissaBits) - 1);
    if (exp == 0) return std::ldexp(static_cast<float>(mant) / (1u << mantissaBits), -14);
    if (exp == 31) return 65504.0f;
    return std::ldexp(1.0f + static_cast<float>(mant) / (1u << mantissaBits), static_cast<int>(exp) - 15);
}

// One pixel of client memory as four values (missing ones as GL fills them: 0, 0, 1).
void DecodeClient(const uint8_t* p, GLenum format, GLenum type, double out[4]) {
    out[0] = out[1] = out[2] = 0.0;
    out[3]                     = 1.0;
    if (type == GL_UNSIGNED_INT_24_8) {
        uint32_t v;
        std::memcpy(&v, p, 4);
        out[0] = (v >> 8) / 16777215.0;
        out[1] = v & 0xFF;
        return;
    }
    if (type == GL_UNSIGNED_INT_10F_11F_11F_REV) {
        uint32_t v;
        std::memcpy(&v, p, 4);
        out[0] = UnpackUFloat(v & 0x7FF, 6);
        out[1] = UnpackUFloat((v >> 11) & 0x7FF, 6);
        out[2] = UnpackUFloat(v >> 22, 5);
        return;
    }
    const int  n    = Components(format);
    const bool norm = !IsIntegerFormat(format);
    for (int c = 0; c < n; ++c) {
        double v = 0;
        switch (type) {
            case GL_UNSIGNED_BYTE: v = p[c]; if (norm) v /= 255.0; break;
            case GL_BYTE: v = static_cast<int8_t>(p[c]); if (norm) v = std::max(v / 127.0, -1.0); break;
            case GL_UNSIGNED_SHORT: { uint16_t s; std::memcpy(&s, p + 2 * c, 2); v = s; if (norm) v /= 65535.0; break; }
            case GL_SHORT: { int16_t s; std::memcpy(&s, p + 2 * c, 2); v = s; if (norm) v = std::max(v / 32767.0, -1.0); break; }
            case GL_HALF_FLOAT: { uint16_t s; std::memcpy(&s, p + 2 * c, 2); v = HalfToFloat(s); break; }
            case GL_FLOAT: { float s; std::memcpy(&s, p + 4 * c, 4); v = s; break; }
            case GL_UNSIGNED_INT: { uint32_t s; std::memcpy(&s, p + 4 * c, 4); v = s; if (norm) v /= 4294967295.0; break; }
            case GL_INT: { int32_t s; std::memcpy(&s, p + 4 * c, 4); v = s; break; }
            default: break;
        }
        out[c] = v;
    }
    if (format == GL_BGR || format == GL_BGRA) std::swap(out[0], out[2]);
}

void EncodeClient(uint8_t* p, GLenum format, GLenum type, const double in[4]) {
    double v4[4] = {in[0], in[1], in[2], in[3]};
    if (format == GL_BGR || format == GL_BGRA) std::swap(v4[0], v4[2]);
    if (type == GL_UNSIGNED_INT_24_8) {
        const uint32_t d = static_cast<uint32_t>(std::clamp(v4[0], 0.0, 1.0) * 16777215.0 + 0.5);
        const uint32_t v = (d << 8) | (static_cast<uint32_t>(v4[1]) & 0xFF);
        std::memcpy(p, &v, 4);
        return;
    }
    const int  n    = Components(format);
    const bool norm = !IsIntegerFormat(format);
    for (int c = 0; c < n; ++c) {
        const double v = v4[c];
        switch (type) {
            case GL_UNSIGNED_BYTE: p[c] = static_cast<uint8_t>(norm ? std::clamp(v, 0.0, 1.0) * 255.0 + 0.5 : v); break;
            case GL_BYTE: p[c] = static_cast<uint8_t>(static_cast<int8_t>(norm ? std::clamp(v, -1.0, 1.0) * 127.0 : v)); break;
            case GL_UNSIGNED_SHORT: { uint16_t s = static_cast<uint16_t>(norm ? std::clamp(v, 0.0, 1.0) * 65535.0 + 0.5 : v); std::memcpy(p + 2 * c, &s, 2); break; }
            case GL_HALF_FLOAT: { uint16_t s = FloatToHalf(static_cast<float>(v)); std::memcpy(p + 2 * c, &s, 2); break; }
            case GL_FLOAT: { float s = static_cast<float>(v); std::memcpy(p + 4 * c, &s, 4); break; }
            case GL_UNSIGNED_INT: { uint32_t s = static_cast<uint32_t>(v); std::memcpy(p + 4 * c, &s, 4); break; }
            case GL_INT: { int32_t s = static_cast<int32_t>(v); std::memcpy(p + 4 * c, &s, 4); break; }
            default: break;
        }
    }
}

// One texel of a Vulkan format, to / from four values.
void EncodeTexel(uint8_t* p, VkFormat f, const double v[4]) {
    auto un8  = [](double x) { return static_cast<uint8_t>(std::clamp(x, 0.0, 1.0) * 255.0 + 0.5); };
    auto un16 = [](double x) { return static_cast<uint16_t>(std::clamp(x, 0.0, 1.0) * 65535.0 + 0.5); };
    auto half = [](double x) { return FloatToHalf(static_cast<float>(x)); };
    switch (f) {
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: for (int c = 0; c < 4; ++c) p[c] = un8(v[c]); break;
        case VK_FORMAT_R8G8_UNORM: p[0] = un8(v[0]); p[1] = un8(v[1]); break;
        case VK_FORMAT_R8_UNORM: p[0] = un8(v[0]); break;
        case VK_FORMAT_R16_UNORM: { uint16_t s = un16(v[0]); std::memcpy(p, &s, 2); break; }
        case VK_FORMAT_R16G16_UNORM: for (int c = 0; c < 2; ++c) { uint16_t s = un16(v[c]); std::memcpy(p + 2 * c, &s, 2); } break;
        case VK_FORMAT_R16G16B16A16_UNORM: for (int c = 0; c < 4; ++c) { uint16_t s = un16(v[c]); std::memcpy(p + 2 * c, &s, 2); } break;
        case VK_FORMAT_R16G16B16A16_SFLOAT: for (int c = 0; c < 4; ++c) { uint16_t s = half(v[c]); std::memcpy(p + 2 * c, &s, 2); } break;
        case VK_FORMAT_R16G16_SFLOAT: for (int c = 0; c < 2; ++c) { uint16_t s = half(v[c]); std::memcpy(p + 2 * c, &s, 2); } break;
        case VK_FORMAT_R16_SFLOAT: { uint16_t s = half(v[0]); std::memcpy(p, &s, 2); break; }
        case VK_FORMAT_R32G32B32A32_SFLOAT: for (int c = 0; c < 4; ++c) { float s = static_cast<float>(v[c]); std::memcpy(p + 4 * c, &s, 4); } break;
        case VK_FORMAT_R32G32_SFLOAT: for (int c = 0; c < 2; ++c) { float s = static_cast<float>(v[c]); std::memcpy(p + 4 * c, &s, 4); } break;
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_D32_SFLOAT: { float s = static_cast<float>(v[0]); std::memcpy(p, &s, 4); break; }
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: {
            const uint32_t s = PackUFloat(static_cast<float>(v[0]), 6) | (PackUFloat(static_cast<float>(v[1]), 6) << 11) |
                               (PackUFloat(static_cast<float>(v[2]), 5) << 22);
            std::memcpy(p, &s, 4);
            break;
        }
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: {
            auto u10 = [](double x) { return static_cast<uint32_t>(std::clamp(x, 0.0, 1.0) * 1023.0 + 0.5); };
            const uint32_t s = u10(v[0]) | (u10(v[1]) << 10) | (u10(v[2]) << 20) |
                               (static_cast<uint32_t>(std::clamp(v[3], 0.0, 1.0) * 3.0 + 0.5) << 30);
            std::memcpy(p, &s, 4);
            break;
        }
        case VK_FORMAT_R8_UINT: p[0] = static_cast<uint8_t>(v[0]); break;
        case VK_FORMAT_R8G8B8A8_UINT: for (int c = 0; c < 4; ++c) p[c] = static_cast<uint8_t>(v[c]); break;
        case VK_FORMAT_R16_UINT: { uint16_t s = static_cast<uint16_t>(v[0]); std::memcpy(p, &s, 2); break; }
        case VK_FORMAT_R32_UINT: { uint32_t s = static_cast<uint32_t>(v[0]); std::memcpy(p, &s, 4); break; }
        case VK_FORMAT_R32G32_UINT: for (int c = 0; c < 2; ++c) { uint32_t s = static_cast<uint32_t>(v[c]); std::memcpy(p + 4 * c, &s, 4); } break;
        case VK_FORMAT_R32G32B32A32_UINT: for (int c = 0; c < 4; ++c) { uint32_t s = static_cast<uint32_t>(v[c]); std::memcpy(p + 4 * c, &s, 4); } break;
        case VK_FORMAT_R32_SINT: { int32_t s = static_cast<int32_t>(v[0]); std::memcpy(p, &s, 4); break; }
        case VK_FORMAT_D16_UNORM: { uint16_t s = un16(v[0]); std::memcpy(p, &s, 2); break; }
        case VK_FORMAT_X8_D24_UNORM_PACK32: { uint32_t s = static_cast<uint32_t>(std::clamp(v[0], 0.0, 1.0) * 16777215.0 + 0.5); std::memcpy(p, &s, 4); break; }
        default: break;
    }
}

void DecodeTexel(const uint8_t* p, VkFormat f, double v[4]) {
    v[0] = v[1] = v[2] = 0.0;
    v[3]               = 1.0;
    auto u16 = [&](int c) { uint16_t s; std::memcpy(&s, p + 2 * c, 2); return s; };
    auto f32 = [&](int c) { float s; std::memcpy(&s, p + 4 * c, 4); return static_cast<double>(s); };
    auto u32 = [&](int c) { uint32_t s; std::memcpy(&s, p + 4 * c, 4); return s; };
    switch (f) {
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: for (int c = 0; c < 4; ++c) v[c] = p[c] / 255.0; break;
        case VK_FORMAT_R8G8_UNORM: v[0] = p[0] / 255.0; v[1] = p[1] / 255.0; break;
        case VK_FORMAT_R8_UNORM: v[0] = p[0] / 255.0; break;
        case VK_FORMAT_R16_UNORM: v[0] = u16(0) / 65535.0; break;
        case VK_FORMAT_R16G16_UNORM: for (int c = 0; c < 2; ++c) v[c] = u16(c) / 65535.0; break;
        case VK_FORMAT_R16G16B16A16_UNORM: for (int c = 0; c < 4; ++c) v[c] = u16(c) / 65535.0; break;
        case VK_FORMAT_R16G16B16A16_SFLOAT: for (int c = 0; c < 4; ++c) v[c] = HalfToFloat(u16(c)); break;
        case VK_FORMAT_R16G16_SFLOAT: for (int c = 0; c < 2; ++c) v[c] = HalfToFloat(u16(c)); break;
        case VK_FORMAT_R16_SFLOAT: v[0] = HalfToFloat(u16(0)); break;
        case VK_FORMAT_R32G32B32A32_SFLOAT: for (int c = 0; c < 4; ++c) v[c] = f32(c); break;
        case VK_FORMAT_R32G32_SFLOAT: for (int c = 0; c < 2; ++c) v[c] = f32(c); break;
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: v[0] = f32(0); break;
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: { uint32_t s = u32(0); v[0] = UnpackUFloat(s & 0x7FF, 6); v[1] = UnpackUFloat((s >> 11) & 0x7FF, 6); v[2] = UnpackUFloat(s >> 22, 5); break; }
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: { uint32_t s = u32(0); v[0] = (s & 1023) / 1023.0; v[1] = ((s >> 10) & 1023) / 1023.0; v[2] = ((s >> 20) & 1023) / 1023.0; v[3] = (s >> 30) / 3.0; break; }
        case VK_FORMAT_R8_UINT: v[0] = p[0]; break;
        case VK_FORMAT_R8G8B8A8_UINT: for (int c = 0; c < 4; ++c) v[c] = p[c]; break;
        case VK_FORMAT_R16_UINT: v[0] = u16(0); break;
        case VK_FORMAT_R32_UINT: v[0] = u32(0); break;
        case VK_FORMAT_R32G32_UINT: v[0] = u32(0); v[1] = u32(1); break;
        case VK_FORMAT_R32G32B32A32_UINT: for (int c = 0; c < 4; ++c) v[c] = u32(c); break;
        case VK_FORMAT_R32_SINT: { int32_t s; std::memcpy(&s, p, 4); v[0] = s; break; }
        case VK_FORMAT_D16_UNORM: v[0] = u16(0) / 65535.0; break;
        case VK_FORMAT_X8_D24_UNORM_PACK32: v[0] = (u32(0) & 0xFFFFFF) / 16777215.0; break;
        case VK_FORMAT_D24_UNORM_S8_UINT: v[0] = (u32(0) & 0xFFFFFF) / 16777215.0; v[1] = u32(0) >> 24; break;
        default: break;
    }
}

// Rows of client pixels into tightly packed texels of `fmt`.
void ConvertIn(const uint8_t* src, GLenum format, GLenum type, GLint align, uint32_t w, uint32_t h, uint32_t d,
               const FormatInfo& fmt, uint8_t* dst) {
    const size_t pb     = ClientPixelBytes(format, type);
    const size_t rowPx  = g->st.unpackRowLength > 0 ? static_cast<size_t>(g->st.unpackRowLength) : w;
    const size_t stride = (rowPx * pb + align - 1) / align * align;
    const size_t tb     = fmt.texelBytes;
    const size_t rows   = static_cast<size_t>(h) * d;
    // Fast paths for the common cases.
    if (fmt.vk == VK_FORMAT_R8G8B8A8_UNORM && type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == GL_RGB || format == GL_RED)) {
        for (size_t r = 0; r < rows; ++r) {
            const uint8_t* s = src + r * stride;
            uint8_t*       o = dst + r * w * 4;
            if (format == GL_RGBA) std::memcpy(o, s, w * 4);
            else if (format == GL_RGB)
                for (uint32_t x = 0; x < w; ++x) { o[4 * x] = s[3 * x]; o[4 * x + 1] = s[3 * x + 1]; o[4 * x + 2] = s[3 * x + 2]; o[4 * x + 3] = 255; }
            else
                for (uint32_t x = 0; x < w; ++x) { o[4 * x] = s[x]; o[4 * x + 1] = 0; o[4 * x + 2] = 0; o[4 * x + 3] = 255; }
        }
        return;
    }
    const bool same = (fmt.vk == VK_FORMAT_R8_UNORM && format == GL_RED && type == GL_UNSIGNED_BYTE) ||
                      (fmt.vk == VK_FORMAT_R8G8_UNORM && format == GL_RG && type == GL_UNSIGNED_BYTE) ||
                      (fmt.vk == VK_FORMAT_R32G32B32A32_SFLOAT && format == GL_RGBA && type == GL_FLOAT) ||
                      (fmt.vk == VK_FORMAT_R32G32_SFLOAT && format == GL_RG && type == GL_FLOAT) ||
                      (fmt.vk == VK_FORMAT_R32_SFLOAT && format == GL_RED && type == GL_FLOAT) ||
                      (fmt.vk == VK_FORMAT_D32_SFLOAT && format == GL_DEPTH_COMPONENT && type == GL_FLOAT) ||
                      (fmt.vk == VK_FORMAT_R16G16B16A16_SFLOAT && format == GL_RGBA && type == GL_HALF_FLOAT) ||
                      (fmt.vk == VK_FORMAT_R32_UINT && format == GL_RED_INTEGER && type == GL_UNSIGNED_INT);
    if (same) {
        for (size_t r = 0; r < rows; ++r) std::memcpy(dst + r * w * tb, src + r * stride, w * tb);
        return;
    }
    if (fmt.vk == VK_FORMAT_R16G16B16A16_SFLOAT && format == GL_RGBA && type == GL_FLOAT) {
        for (size_t r = 0; r < rows; ++r) {
            const auto* s = reinterpret_cast<const float*>(src + r * stride);
            auto*       o = reinterpret_cast<uint16_t*>(dst + r * w * tb);
            for (uint32_t c = 0; c < w * 4; ++c) o[c] = FloatToHalf(s[c]);
        }
        return;
    }
    for (size_t r = 0; r < rows; ++r)
        for (uint32_t x = 0; x < w; ++x) {
            double v[4];
            DecodeClient(src + r * stride + x * pb, format, type, v);
            EncodeTexel(dst + (r * w + x) * tb, fmt.vk, v);
        }
}

uint32_t FullChain(uint32_t w, uint32_t h, uint32_t d) {
    uint32_t m = std::max({w, h, d}), n = 1;
    while (m > 1) { m >>= 1; ++n; }
    return n;
}

void Transition(VkImage image, VkImageAspectFlags aspect) {
    EndScope();
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask     = VK_PIPELINE_STAGE_2_NONE;
    ib.dstStageMask     = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask    = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
    ib.image            = image;
    ib.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers    = &ib;
    vkCmdPipelineBarrier2(Cmd(), &di);
}

void ReleaseImage(Texture& t) {
    if (!t.image) return;
    VkImage       img   = t.image;
    VmaAllocation alloc = t.alloc;
    auto          views = std::move(t.views);
    t.views.clear();
    t.viewCache.view = VK_NULL_HANDLE;
    t.image = VK_NULL_HANDLE;
    t.alloc = nullptr;
    DeferDelete([img, alloc, views]() {
        for (auto& [k, v] : views) vkDestroyImageView(g->dev, v, nullptr);
        MemoryGiven(alloc);
        vmaDestroyImage(g->vma, img, alloc);
    });
}

GLenum BaseTarget(GLenum target) {
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return GL_TEXTURE_CUBE_MAP;
    return target;
}

// A new image for `t` (the old one, if any, copied into it where both have the level and layer).
bool CreateImage(Texture& t, GLenum target, const FormatInfo& fmt, uint32_t w, uint32_t h, uint32_t d, uint32_t layers,
                 uint32_t levels) {
    SE_FRAME_PART("vk: make texture");
    if (fmt.vk == VK_FORMAT_UNDEFINED) {
        LogOnce("texture format " + std::to_string(t.internalFormat) + " not supported");
        return false;
    }
    if (fmt.block && !g->blockTextures) {
        LogOnce("compressed texture on a device without textureCompressionBC");
        return false;
    }
    const bool cube = target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_CUBE_MAP_ARRAY;
    const bool is3d = target == GL_TEXTURE_3D;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType   = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format      = fmt.vk;
    ci.extent      = {std::max(w, 1u), std::max(h, 1u), is3d ? std::max(d, 1u) : 1u};
    ci.mipLevels   = levels;
    ci.arrayLayers = is3d ? 1 : std::max(layers, 1u);
    ci.samples     = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
    const VkFormatFeatureFlags feats = Features(fmt.vk);
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (fmt.depth) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (feats & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const bool storage = !fmt.depth && (feats & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
    if (storage) {
        ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    if (cube && ci.arrayLayers % 6 == 0 && w == h) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (is3d) ci.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (w * h >= 1024 * 1024 || (ci.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && w * h >= 512 * 512)
        ac.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VkImage       img   = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    VkResult      r     = vmaCreateImage(g->vma, &ci, &ac, &img, &alloc, nullptr);
    if (r != VK_SUCCESS) {
        SE_LOG_ERROR("[vkgl] image {}x{}x{} format {} failed: {}", w, h, d, static_cast<int>(fmt.vk), static_cast<int>(r));
        return false;
    }
    MemoryTaken(alloc, g_site, "backbuffer");
    if (g->SetDebugUtilsObjectNameEXT && !t.name.empty()) {
        VkDebugUtilsObjectNameInfoEXT ni{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        ni.objectType   = VK_OBJECT_TYPE_IMAGE;
        ni.objectHandle = reinterpret_cast<uint64_t>(img);
        ni.pObjectName  = t.name.c_str();
        g->SetDebugUtilsObjectNameEXT(g->dev, &ni);
    }
    Transition(img, fmt.aspect);
    if (t.image && t.fmt.vk == fmt.vk && t.width == w && t.height == h && t.depth == d) {
        // Same picture, more levels or layers: keep what the old image held.
        std::vector<VkImageCopy> regions;
        const uint32_t lv = std::min(t.levels, levels), ly = std::min(t.layers, layers);
        for (uint32_t l = 0; l < lv; ++l) {
            VkImageCopy rc{};
            rc.srcSubresource = {fmt.aspect, l, 0, is3d ? 1u : ly};
            rc.dstSubresource = rc.srcSubresource;
            rc.extent = {std::max(w >> l, 1u), std::max(h >> l, 1u), is3d ? std::max(d >> l, 1u) : 1u};
            regions.push_back(rc);
        }
        Barrier();
        vkCmdCopyImage(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, img, VK_IMAGE_LAYOUT_GENERAL,
                       static_cast<uint32_t>(regions.size()), regions.data());
        MarkWritten();
    }
    ReleaseImage(t);
    t.image   = img;
    t.alloc   = alloc;
    t.fmt     = fmt;
    t.width   = w;
    t.height  = h;
    t.depth   = is3d ? d : 1;
    t.layers  = is3d ? 1 : std::max(layers, 1u);
    t.levels  = levels;
    t.storage = storage;
    if (!t.target) t.target = target;
    // Framebuffers holding this texture see a new image.
    for (auto& [n, fb] : g->framebuffers) {
        for (auto& a : fb->color)
            if (a.tex && Tex(a.tex) == &t) fb->generation++;
        if (fb->depth.tex && Tex(fb->depth.tex) == &t) fb->generation++;
    }
    if (g->backColor && (Tex(g->backColor) == &t || Tex(g->backDepth) == &t)) g->defaultFb.generation++;
    return true;
}

void Upload(Texture& t, uint32_t level, uint32_t layer, int32_t x, int32_t y, int32_t z, uint32_t w, uint32_t h,
            uint32_t d, uint32_t layerCount, GLenum format, GLenum type, const void* data) {
    if (g->tracing) Trace("upload %s level %u layer %u at %d,%d,%d size %ux%ux%u x%u", TexDesc(NameOf(t)).c_str(), level, layer, x, y, z, w, h, d, layerCount);
    if (!data || !t.image || w == 0 || h == 0) return;
    if (t.fmt.depth && t.fmt.stencil) {
        LogOnce("upload into a depth-stencil texture skipped");
        return;
    }
    if (t.fmt.block) {
        LogOnce("plain texels into a compressed texture skipped");
        return;
    }
    const uint32_t rows  = h * d * layerCount;
    const size_t   bytes = static_cast<size_t>(w) * rows * t.fmt.texelBytes;
    Slice          s     = RingAlloc(bytes, 16);
    if (!s.ptr) return;
    g_tally.uploaded += bytes, ++g_tally.copies;
    ConvertIn(static_cast<const uint8_t*>(data), format, type, g->st.unpackAlignment, w, h, d * layerCount, t.fmt, s.ptr);
    EndScope();
    Barrier();
    VkBufferImageCopy bc{};
    bc.bufferOffset      = s.offset;
    bc.imageSubresource  = {t.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, level, layer, layerCount};
    bc.imageOffset       = {x, y, z};
    bc.imageExtent       = {w, h, d};
    vkCmdCopyBufferToImage(Cmd(), s.buf, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    MarkWritten();
}

}  // namespace

size_t ClientImageBytes(const State& packed, GLenum format, GLenum type, GLsizei w, size_t rows) {
    if (w <= 0 || rows == 0) return 0;
    const auto   pixel = static_cast<size_t>(ClientPixelBytes(format, type)), align = static_cast<size_t>(packed.unpackAlignment);
    const auto   wide   = static_cast<size_t>(packed.unpackRowLength > 0 ? packed.unpackRowLength : w);
    const size_t stride = (wide * pixel + align - 1) / align * align;
    return stride * (rows - 1) + static_cast<size_t>(w) * pixel;  // (no padding is read after the last row)
}

uint16_t FloatToHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000;
    int32_t        exp  = static_cast<int32_t>((x >> 23) & 0xFF) - 127 + 15;
    uint32_t       mant = x & 0x7FFFFF;
    if (((x >> 23) & 0xFF) == 0xFF) return static_cast<uint16_t>(sign | 0x7C00 | (mant ? 0x200 : 0));
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00);
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000;
        const uint32_t shift = static_cast<uint32_t>(14 - exp);
        uint32_t       h     = mant >> shift;
        if ((mant >> (shift - 1)) & 1) ++h;  // round
        return static_cast<uint16_t>(sign | h);
    }
    uint32_t h = sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13);
    if (mant & 0x1000) ++h;  // round to nearest
    return static_cast<uint16_t>(h);
}

float HalfToFloat(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16, exp = (h >> 10) & 0x1F, mant = h & 0x3FF;
    uint32_t       x;
    if (exp == 0) {
        if (mant == 0) x = sign;
        else {
            float v = std::ldexp(static_cast<float>(mant), -24);
            return (h & 0x8000) ? -v : v;
        }
    } else if (exp == 31) x = sign | 0x7F800000 | (mant << 13);
    else x = sign | ((exp + 112) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}

VkCompareOp CompareOp(GLenum f) {
    switch (f) {
        case GL_NEVER: return VK_COMPARE_OP_NEVER;
        case GL_LESS: return VK_COMPARE_OP_LESS;
        case GL_EQUAL: return VK_COMPARE_OP_EQUAL;
        case GL_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case GL_GREATER: return VK_COMPARE_OP_GREATER;
        case GL_NOTEQUAL: return VK_COMPARE_OP_NOT_EQUAL;
        case GL_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default: return VK_COMPARE_OP_ALWAYS;
    }
}

// --- textures ------------------------------------------------------------------------------------

namespace {
// The slot of a name in the index it belongs to (null past what an index may hold).
template <class T>
T** IndexSlot(std::vector<T*>& index, GLuint at, bool grow) {
    if (at >= (1u << 22)) return nullptr;
    if (at >= index.size()) {
        if (!grow) return nullptr;
        index.resize(at + 1 + at / 2, nullptr);
    }
    return &index[at];
}
Texture** TexSlot(GLuint name, bool grow) {
    return name >= kInternalNames ? IndexSlot(g->texInternalIndex, name - kInternalNames, grow) : IndexSlot(g->texIndex, name, grow);
}
}  // namespace

Texture* Tex(GLuint name) {
    if (Texture** at = TexSlot(name, false); at && *at) return *at;
    auto it = g->textures.find(name);
    if (it == g->textures.end()) return nullptr;
    if (Texture** at = TexSlot(name, true)) *at = it->second.get();
    return it->second.get();
}

GLuint NameOf(const Texture& t) {
    for (const auto& [n, p] : g->textures)
        if (p.get() == &t) return n;
    return 0;
}

Texture* NewInternalTexture(GLuint* name) {
    *name                = g->nextInternal++;
    auto& t              = g->textures[*name];
    t                    = std::make_unique<Texture>();
    return t.get();
}

Texture* BoundTexture(GLenum target) {
    const State::Unit& u = g->st.units[g->st.activeUnit];
    GLuint             n = 0;
    switch (BaseTarget(target)) {
        case GL_TEXTURE_2D: n = u.tex2D; break;
        case GL_TEXTURE_2D_ARRAY: n = u.tex2DArray; break;
        case GL_TEXTURE_3D: n = u.tex3D; break;
        case GL_TEXTURE_CUBE_MAP: n = u.texCube; break;
        case GL_TEXTURE_CUBE_MAP_ARRAY: n = u.texCubeArray; break;
        default: LogOnce("texture target " + std::to_string(target) + " not supported"); return nullptr;
    }
    return n ? Tex(n) : nullptr;
}

void TexImage(Texture& t, GLenum target, GLint level, GLenum internalFormat, GLsizei w, GLsizei h, GLsizei d,
              GLenum format, GLenum type, const void* data) {
    const GLenum base = BaseTarget(target);
    if (t.immutable) {
        LogOnce("glTexImage on an immutable texture");
        return;
    }
    const FormatInfo fmt   = FormatFor(internalFormat);
    const bool       is3d  = base == GL_TEXTURE_3D;
    const bool       cube  = base == GL_TEXTURE_CUBE_MAP;
    const uint32_t   layers = cube ? 6u : (base == GL_TEXTURE_2D_ARRAY || base == GL_TEXTURE_CUBE_MAP_ARRAY) ? d : 1u;
    // Level 0 sets the picture's size; other levels must fit the chain it starts.
    const uint32_t bw = level == 0 ? w : t.width, bh = level == 0 ? h : t.height, bd = level == 0 ? (is3d ? d : 1) : t.depth;
    t.internalFormat = internalFormat;
    const bool same = t.image && t.fmt.vk == fmt.vk && t.width == bw && t.height == bh && t.depth == bd && t.layers == layers;
    if (!same || static_cast<uint32_t>(level) >= t.levels) {
        uint32_t levels = 1;
        if (same) levels = std::max(static_cast<uint32_t>(level) + 1, FullChain(bw, bh, bd));
        else if (level > 0) levels = std::max(static_cast<uint32_t>(level) + 1, FullChain(bw, bh, bd));
        if (!CreateImage(t, base, fmt, bw, bh, bd, layers, levels)) return;
    }
    t.target = base;
    if (!data) return;
    const uint32_t lw = std::max(t.width >> level, 1u), lh = std::max(t.height >> level, 1u);
    if (cube) Upload(t, level, target - GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, 0, 0, lw, lh, 1, 1, format, type, data);
    else if (is3d) Upload(t, level, 0, 0, 0, 0, lw, lh, std::max(t.depth >> level, 1u), 1, format, type, data);
    else Upload(t, level, 0, 0, 0, 0, lw, lh, 1, layers, format, type, data);
}

void TexStorage(Texture& t, GLenum target, GLsizei levels, GLenum internalFormat, GLsizei w, GLsizei h, GLsizei d) {
    const GLenum base = BaseTarget(target);
    const bool   is3d = base == GL_TEXTURE_3D;
    const uint32_t layers = base == GL_TEXTURE_CUBE_MAP ? 6u : (base == GL_TEXTURE_2D_ARRAY || base == GL_TEXTURE_CUBE_MAP_ARRAY) ? d : 1u;
    t.internalFormat = internalFormat;
    ReleaseImage(t);
    if (CreateImage(t, base, FormatFor(internalFormat), w, h, is3d ? d : 1, layers, std::max(levels, 1))) {
        t.immutable = true;
        t.target    = base;
    }
}

void TexSubImage(Texture& t, GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                 GLenum format, GLenum type, const void* data) {
    const GLenum base = BaseTarget(target);
    if (!t.image || static_cast<uint32_t>(level) >= t.levels) return;
    if (base == GL_TEXTURE_CUBE_MAP && target != GL_TEXTURE_CUBE_MAP)
        Upload(t, level, target - GL_TEXTURE_CUBE_MAP_POSITIVE_X, x, y, 0, w, h, 1, 1, format, type, data);
    else if (base == GL_TEXTURE_3D) Upload(t, level, 0, x, y, z, w, h, d, 1, format, type, data);
    else if (base == GL_TEXTURE_2D_ARRAY || base == GL_TEXTURE_CUBE_MAP_ARRAY)
        Upload(t, level, static_cast<uint32_t>(z), x, y, 0, w, h, 1, static_cast<uint32_t>(d), format, type, data);
    else Upload(t, level, 0, x, y, 0, w, h, 1, 1, format, type, data);
}

namespace {

// The blocks of one level as they are, into the image (rows of blocks packed, as GL's).
void UploadBlocks(Texture& t, const BlockRegion& at, size_t size, const void* data) {
    if (!data || !t.image || at.w == 0 || at.h == 0 || at.layers == 0 || size == 0) return;
    if (at.level >= t.levels || at.layer >= t.layers || at.layers > t.layers - at.layer) {
        LogOnce("compressed upload outside its texture's levels or layers skipped");
        return;
    }
    const size_t need = static_cast<size_t>((at.w + 3) / 4) * ((at.h + 3) / 4) * t.fmt.block * at.layers;
    if (size < need) {
        LogOnce("compressed upload smaller than its blocks skipped");
        return;
    }
    Slice s = RingAlloc(need, 16);
    if (!s.ptr) return;
    g_tally.uploaded += need, ++g_tally.copies;
    std::memcpy(s.ptr, data, need);
    EndScope();
    Barrier();
    VkBufferImageCopy bc{};
    bc.bufferOffset     = s.offset;
    bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, at.level, at.layer, at.layers};
    bc.imageOffset      = {at.x, at.y, 0};
    bc.imageExtent      = {at.w, at.h, 1};
    vkCmdCopyBufferToImage(Cmd(), s.buf, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    MarkWritten();
}

}  // namespace

void CompressedTexImage(Texture& t, GLenum target, GLint level, GLenum internalFormat, GLsizei w, GLsizei h, GLsizei size,
                        const void* data) {
    const GLenum base = BaseTarget(target);
    if (base != GL_TEXTURE_2D) {
        LogOnce("compressed texture target " + std::to_string(target) + " not supported");
        return;
    }
    if (t.immutable) {
        LogOnce("glCompressedTexImage on an immutable texture");
        return;
    }
    const FormatInfo fmt = FormatFor(internalFormat);
    if (!fmt.block) {
        LogOnce("compressed format " + std::to_string(internalFormat) + " not supported");
        return;
    }
    const uint32_t bw = level == 0 ? w : t.width, bh = level == 0 ? h : t.height;
    t.internalFormat = internalFormat;
    const bool same = t.image && t.fmt.vk == fmt.vk && t.width == bw && t.height == bh;
    if (!same || static_cast<uint32_t>(level) >= t.levels) {
        const uint32_t levels = level > 0 || same ? std::max(static_cast<uint32_t>(level) + 1, FullChain(bw, bh, 1)) : 1u;
        if (!CreateImage(t, base, fmt, bw, bh, 1, 1, levels)) return;
    }
    t.target = base;
    BlockRegion whole;
    whole.level = static_cast<uint32_t>(level);
    whole.w     = std::max(t.width >> level, 1u);
    whole.h     = std::max(t.height >> level, 1u);
    UploadBlocks(t, whole, static_cast<size_t>(size), data);
}

void CompressedTexSubImage(Texture& t, GLenum target, const BlockRegion& at, GLsizei size, const void* data) {
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_2D_ARRAY) {
        LogOnce("compressed texture target " + std::to_string(target) + " not supported");
        return;
    }
    if (!t.image || !t.fmt.block || size <= 0) return;
    UploadBlocks(t, at, static_cast<size_t>(size), data);
}

void GenerateMips(Texture& t) {
    if (g->tracing) Trace("mips %s", TexDesc(NameOf(t)).c_str());
    if (!t.image) return;
    if (t.fmt.block) {
        LogOnce("glGenerateMipmap on a compressed texture (its file must hold the levels)");
        return;
    }
    const uint32_t chain  = FullChain(t.width, t.height, t.depth);
    const uint32_t wanted = std::min(chain, static_cast<uint32_t>(std::max(t.maxLevel, 0)) + 1);
    if (t.levels < wanted) {
        if (t.immutable) return;
        if (!CreateImage(t, t.target, t.fmt, t.width, t.height, t.depth, t.layers, wanted)) return;
    }
    const uint32_t last = std::min(t.levels, wanted);
    const bool linear = (Features(t.fmt.vk) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) && !t.fmt.depth;
    EndScope();
    for (uint32_t l = 1; l < last; ++l) {
        Barrier();
        VkImageBlit bl{};
        bl.srcSubresource = {t.fmt.aspect, l - 1, 0, t.layers};
        bl.srcOffsets[1]  = {static_cast<int32_t>(std::max(t.width >> (l - 1), 1u)), static_cast<int32_t>(std::max(t.height >> (l - 1), 1u)),
                             static_cast<int32_t>(std::max(t.depth >> (l - 1), 1u))};
        bl.dstSubresource = {t.fmt.aspect, l, 0, t.layers};
        bl.dstOffsets[1]  = {static_cast<int32_t>(std::max(t.width >> l, 1u)), static_cast<int32_t>(std::max(t.height >> l, 1u)),
                             static_cast<int32_t>(std::max(t.depth >> l, 1u))};
        vkCmdBlitImage(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                       linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        MarkWritten();
    }
}

void DestroyTexture(GLuint name) {
    auto it = g->textures.find(name);
    if (it == g->textures.end()) return;
    ReleaseImage(*it->second);
    for (auto& u : g->st.units) {
        GLuint* all[] = {&u.tex2D, &u.tex2DArray, &u.tex3D, &u.texCube, &u.texCubeArray};
        for (GLuint* p : all)
            if (*p == name) *p = 0;
    }
    for (auto& im : g->st.images)
        if (im.tex == name) im.tex = 0;
    if (Texture** at = TexSlot(name, false)) *at = nullptr;
    g->textures.erase(it);
}

VkImageView View(Texture& t, VkImageViewType type, uint32_t baseLevel, uint32_t levelCount, uint32_t baseLayer,
                 uint32_t layerCount, VkFormat format, VkImageAspectFlags aspect) {
    if (!t.image) return VK_NULL_HANDLE;
    if (format == VK_FORMAT_UNDEFINED) format = t.fmt.vk;
    if (!aspect) aspect = t.fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    const uint64_t key = static_cast<uint64_t>(type) | (static_cast<uint64_t>(baseLevel) << 4) |
                         (static_cast<uint64_t>(levelCount) << 9) | (static_cast<uint64_t>(baseLayer) << 14) |
                         (static_cast<uint64_t>(layerCount) << 26) | (static_cast<uint64_t>(format) << 38) |
                         (static_cast<uint64_t>(aspect) << 58);
    auto it = t.views.find(key);
    if (it != t.views.end()) return it->second;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = t.image;
    vi.viewType         = type;
    vi.format           = format;
    vi.subresourceRange = {aspect, baseLevel, levelCount, baseLayer, layerCount};
    VkImageView v       = VK_NULL_HANDLE;
    if (vkCreateImageView(g->dev, &vi, nullptr, &v) != VK_SUCCESS) {
        LogOnce("image view failed for " + t.name);
        return VK_NULL_HANDLE;
    }
    t.views[key] = v;
    return v;
}

VkImageView SampleView(Texture& t, VkImageViewType type) {
    Texture::ViewCache& c = t.viewCache;
    if (c.view && c.type == type && c.target == t.target && c.base == t.baseLevel && c.max == t.maxLevel && c.levels == t.levels &&
        c.layers == t.layers)
        return c.view;
    const VkImageViewType asked = type;
    const uint32_t base  = std::min(static_cast<uint32_t>(std::max(t.baseLevel, 0)), t.levels - 1);
    const uint32_t top   = std::min(static_cast<uint32_t>(std::max(t.maxLevel, 0)), t.levels - 1);
    const uint32_t count = top >= base ? top - base + 1 : 1;
    uint32_t       layers = t.layers;
    if (type == VK_IMAGE_VIEW_TYPE_2D || type == VK_IMAGE_VIEW_TYPE_3D) layers = 1;
    if (type == VK_IMAGE_VIEW_TYPE_CUBE) layers = 6;
    if (type == VK_IMAGE_VIEW_TYPE_3D && t.target != GL_TEXTURE_3D) type = VK_IMAGE_VIEW_TYPE_2D;
    if (t.target == GL_TEXTURE_3D) type = VK_IMAGE_VIEW_TYPE_3D;
    const VkImageView v = View(t, type, base, count, 0, layers);
    if (v) c = {asked, t.target, t.baseLevel, t.maxLevel, t.levels, t.layers, v};
    return v;
}

namespace {
VkSampler MakeSampler(const Texture& t, bool shadow) {
    const SamplerState& s       = t.sampler;
    const bool          intFmt  = t.fmt.kind != 0;
    const bool          mipped  = s.minFilter == GL_NEAREST_MIPMAP_NEAREST || s.minFilter == GL_LINEAR_MIPMAP_NEAREST ||
                         s.minFilter == GL_NEAREST_MIPMAP_LINEAR || s.minFilter == GL_LINEAR_MIPMAP_LINEAR;
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ci.magFilter  = (s.magFilter == GL_NEAREST || intFmt) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.minFilter  = (intFmt || s.minFilter == GL_NEAREST || s.minFilter == GL_NEAREST_MIPMAP_NEAREST ||
                    s.minFilter == GL_NEAREST_MIPMAP_LINEAR) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = (s.minFilter == GL_NEAREST_MIPMAP_LINEAR || s.minFilter == GL_LINEAR_MIPMAP_LINEAR)
                        ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    auto wrap = [](GLenum w) {
        switch (w) {
            case GL_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            case GL_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            case GL_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    };
    ci.addressModeU = wrap(s.wrapS);
    ci.addressModeV = wrap(s.wrapT);
    ci.addressModeW = wrap(s.wrapR);
    ci.mipLodBias   = s.lodBias;
    ci.minLod       = std::max(s.minLod, 0.0f);
    ci.maxLod       = mipped ? std::min(s.maxLod, 1000.0f) : 0.25f;
    if (s.maxAniso > 1.0f && !intFmt && ci.minFilter == VK_FILTER_LINEAR) {
        ci.anisotropyEnable = VK_TRUE;
        ci.maxAnisotropy    = std::min(s.maxAniso, g->maxAniso);
    }
    if (shadow) {
        ci.compareEnable = VK_TRUE;
        ci.compareOp     = CompareOp(s.compareFunc);
    }
    VkSamplerCustomBorderColorCreateInfoEXT cb{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    const float* b = s.border;
    if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    else if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1) ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    else if (b[0] == 1 && b[1] == 1 && b[2] == 1 && b[3] == 1) ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    else if (g->customBorder) {
        ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        std::memcpy(cb.customBorderColor.float32, b, 16);
        cb.format = VK_FORMAT_UNDEFINED;
        ci.pNext  = &cb;
    } else ci.borderColor = b[0] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    if (intFmt && ci.borderColor <= VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE)
        ci.borderColor = static_cast<VkBorderColor>(ci.borderColor + 1);  // the INT_ twin
    // Key: every field that went in.
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(ci.magFilter); mix(ci.minFilter); mix(ci.mipmapMode); mix(ci.addressModeU); mix(ci.addressModeV); mix(ci.addressModeW);
    uint32_t fb;
    std::memcpy(&fb, &ci.mipLodBias, 4); mix(fb);
    std::memcpy(&fb, &ci.minLod, 4); mix(fb);
    std::memcpy(&fb, &ci.maxLod, 4); mix(fb);
    std::memcpy(&fb, &ci.maxAnisotropy, 4); mix(fb);
    mix(ci.anisotropyEnable); mix(ci.compareEnable); mix(ci.compareOp); mix(ci.borderColor);
    for (int i = 0; i < 4; ++i) { std::memcpy(&fb, &b[i], 4); mix(fb); }
    auto it = g->samplers.find(h);
    if (it != g->samplers.end()) return it->second;
    VkSampler smp = VK_NULL_HANDLE;
    vkCreateSampler(g->dev, &ci, nullptr, &smp);
    g->samplers[h] = smp;
    return smp;
}
}  // namespace

VkSampler SamplerFor(const Texture& t, bool shadow, GLuint samplerObject) {
    if (samplerObject) LogOnce("sampler objects are not supported; the texture's own settings are used");
    Texture::SamplerCache& c = t.smpCache[shadow ? 1 : 0];
    if (c.sampler && c.kind == t.fmt.kind && std::memcmp(&c.from, &t.sampler, sizeof(SamplerState)) == 0) return c.sampler;
    c.sampler = MakeSampler(t, shadow);
    c.from    = t.sampler;
    c.kind    = t.fmt.kind;
    return c.sampler;
}

GLuint Dummy(VkImageViewType type, bool shadow) {
    const uint64_t key = static_cast<uint64_t>(type) * 2 + (shadow ? 1 : 0);
    // (Asked for every sampler of every draw: the few kinds in an array first.)
    static GLuint known[16] = {};
    if (key < 16 && known[key] && Tex(known[key])) return known[key];
    auto it = g->dummies.find(key);
    if (it != g->dummies.end()) {
        if (key < 16) known[key] = it->second;
        return it->second;
    }
    GLuint   name = 0;
    Texture* t    = NewInternalTexture(&name);
    t->name       = "unbound texture";
    GLenum   target = GL_TEXTURE_2D;
    uint32_t layers = 1;
    switch (type) {
        case VK_IMAGE_VIEW_TYPE_2D_ARRAY: target = GL_TEXTURE_2D_ARRAY; break;
        case VK_IMAGE_VIEW_TYPE_3D: target = GL_TEXTURE_3D; break;
        case VK_IMAGE_VIEW_TYPE_CUBE: target = GL_TEXTURE_CUBE_MAP; layers = 6; break;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: target = GL_TEXTURE_CUBE_MAP_ARRAY; layers = 6; break;
        default: break;
    }
    const GLenum fmt = shadow ? GL_DEPTH_COMPONENT32F : GL_RGBA8;
    CreateImage(*t, target, FormatFor(fmt), 1, 1, 1, layers, 1);
    t->target = target;
    t->sampler.minFilter = GL_NEAREST;
    t->sampler.magFilter = GL_NEAREST;
    if (shadow) {
        const float one[6] = {1, 1, 1, 1, 1, 1};
        Upload(*t, 0, 0, 0, 0, 0, 1, 1, 1, layers, GL_DEPTH_COMPONENT, GL_FLOAT, one);
    } else {
        const uint8_t black[24] = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
        Upload(*t, 0, 0, 0, 0, 0, 1, 1, 1, layers, GL_RGBA, GL_UNSIGNED_BYTE, black);
    }
    g->dummies[key] = name;
    return name;
}

void ReadImage(Texture& t, uint32_t level, uint32_t layer, int x, int y, int w, int h, GLenum format, GLenum type,
               void* dst, GLint packAlignment) {
    SE_FRAME_SCOPE("wait: picture read back");
    if (g->tracing) Trace("read %s level %u layer %u %dx%d", TexDesc(NameOf(t)).c_str(), level, layer, w, h);
    if (!t.image || w <= 0 || h <= 0 || !dst) return;
    if (t.fmt.block) {
        LogOnce("reading back a compressed texture skipped");
        return;
    }
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * h * t.fmt.texelBytes;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer          buf   = VK_NULL_HANDLE;
    VmaAllocation     alloc = nullptr;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(g->vma, &bi, &ac, &buf, &alloc, &info) != VK_SUCCESS) return;
    EndScope();
    Barrier();
    VkImageAspectFlags aspect = t.fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkBufferImageCopy bc{};
    bc.imageSubresource = {aspect, level, t.target == GL_TEXTURE_3D ? 0u : layer, 1};
    bc.imageOffset      = {x, y, t.target == GL_TEXTURE_3D ? static_cast<int32_t>(layer) : 0};
    bc.imageExtent      = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    vkCmdCopyImageToBuffer(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &bc);
    MarkWritten();
    Flush(true);
    vmaInvalidateAllocation(g->vma, alloc, 0, VK_WHOLE_SIZE);
    // D24S8 copies out only the depth aspect: packed into 32 bits with the top byte undefined.
    const VkFormat srcFmt = t.fmt.vk == VK_FORMAT_D24_UNORM_S8_UINT ? VK_FORMAT_X8_D24_UNORM_PACK32 : t.fmt.vk;
    const uint8_t* src    = static_cast<const uint8_t*>(info.pMappedData);
    const size_t   pb     = ClientPixelBytes(format, type);
    const size_t   stride = (w * pb + packAlignment - 1) / packAlignment * packAlignment;
    uint8_t*       out    = static_cast<uint8_t*>(dst);
    const bool     rgba8  = srcFmt == VK_FORMAT_R8G8B8A8_UNORM && type == GL_UNSIGNED_BYTE;
    for (int r = 0; r < h; ++r) {
        const uint8_t* s = src + static_cast<size_t>(r) * w * t.fmt.texelBytes;
        uint8_t*       o = out + r * stride;
        if (rgba8 && format == GL_RGBA) std::memcpy(o, s, static_cast<size_t>(w) * 4);
        else if (rgba8 && format == GL_RGB)
            for (int c = 0; c < w; ++c) { o[3 * c] = s[4 * c]; o[3 * c + 1] = s[4 * c + 1]; o[3 * c + 2] = s[4 * c + 2]; }
        else
            for (int c = 0; c < w; ++c) {
                double v[4];
                DecodeTexel(s + static_cast<size_t>(c) * t.fmt.texelBytes, srcFmt, v);
                EncodeClient(o + c * pb, format, type, v);
            }
    }
    DeferDelete([buf, alloc]() { vmaDestroyBuffer(g->vma, buf, alloc); });
}

namespace {

struct HostCopy {
    VkBuffer      buf    = VK_NULL_HANDLE;
    VmaAllocation alloc  = nullptr;
    const void*   mapped = nullptr;
};

// The buffer copied, by the commands of this frame, to where the CPU will read it.
HostCopy CopyToHost(Buffer& b, VkDeviceSize offset, VkDeviceSize size) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    HostCopy          out;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(g->vma, &bi, &ac, &out.buf, &out.alloc, &info) != VK_SUCCESS) return {};
    out.mapped = info.pMappedData;
    EndScope();
    Barrier();
    VkBufferCopy region{};
    region.srcOffset = b.cur.offset + offset;
    region.size      = size;
    vkCmdCopyBuffer(Cmd(), b.cur.buf, out.buf, 1, &region);
    MarkWritten();
    return out;
}

}  // namespace

void ReadBuffer(Buffer& b, GLintptr offset, GLsizeiptr size, void* dst) {
    SE_FRAME_SCOPE("wait: buffer read back");
    if (!b.cur.buf || size <= 0 || !dst) return;
    const HostCopy copy = CopyToHost(b, static_cast<VkDeviceSize>(offset), static_cast<VkDeviceSize>(size));
    if (!copy.buf) return;
    Flush(true);
    vmaInvalidateAllocation(g->vma, copy.alloc, 0, VK_WHOLE_SIZE);
    std::memcpy(dst, copy.mapped, static_cast<size_t>(size));
    DeferDelete([copy]() { vmaDestroyBuffer(g->vma, copy.buf, copy.alloc); });
}

// (What a frame defers runs once its fence has been passed: the copy is done by then.)
void ReadBufferLater(Buffer& b, const std::shared_ptr<Arrival>& out) {
    if (!b.cur.buf || out->bytes.empty()) return;
    const HostCopy copy = CopyToHost(b, 0, out->bytes.size());
    if (!copy.buf) return;
    DeferDelete([copy, out]() {
        vmaInvalidateAllocation(g->vma, copy.alloc, 0, VK_WHOLE_SIZE);
        std::memcpy(out->bytes.data(), copy.mapped, out->bytes.size());
        out->there.store(true, std::memory_order_release);
        vmaDestroyBuffer(g->vma, copy.buf, copy.alloc);
    });
}

void CopyImage(Texture& src, GLint srcLevel, GLint sx, GLint sy, GLint sz, Texture& dst, GLint dstLevel, GLint dx,
               GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei d) {
    if (g->tracing) Trace("copy %s level %d -> %s level %d, %dx%dx%d", TexDesc(NameOf(src)).c_str(), srcLevel, TexDesc(NameOf(dst)).c_str(), dstLevel, w, h, d);
    if (!src.image || !dst.image) return;
    EndScope();
    Barrier();
    const bool s3 = src.target == GL_TEXTURE_3D, d3 = dst.target == GL_TEXTURE_3D;
    VkImageCopy rc{};
    rc.srcSubresource = {src.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, static_cast<uint32_t>(srcLevel),
                         s3 ? 0u : static_cast<uint32_t>(sz), s3 ? 1u : static_cast<uint32_t>(d)};
    rc.srcOffset      = {sx, sy, s3 ? sz : 0};
    rc.dstSubresource = {dst.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, static_cast<uint32_t>(dstLevel),
                         d3 ? 0u : static_cast<uint32_t>(dz), d3 ? 1u : static_cast<uint32_t>(d)};
    rc.dstOffset      = {dx, dy, d3 ? dz : 0};
    rc.extent         = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), (s3 && d3) ? static_cast<uint32_t>(d) : 1u};
    vkCmdCopyImage(Cmd(), src.image, VK_IMAGE_LAYOUT_GENERAL, dst.image, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
    MarkWritten();
}

// --- buffers -------------------------------------------------------------------------------------

Buffer* Buf(GLuint name) {
    if (Buffer** at = IndexSlot(g->bufIndex, name, false); at && *at) return *at;
    auto it = g->buffers.find(name);
    if (it == g->buffers.end()) return nullptr;
    if (Buffer** at = IndexSlot(g->bufIndex, name, true)) *at = it->second.get();
    return it->second.get();
}

namespace {
constexpr VkBufferUsageFlags kBufUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT;

void ReleaseOwn(Buffer& b) {
    if (!b.own) return;
    VkBuffer      buf   = b.own;
    VmaAllocation alloc = b.ownAlloc;
    b.own               = VK_NULL_HANDLE;
    b.ownAlloc          = nullptr;
    DeferDelete([buf, alloc]() { MemoryGiven(alloc), vmaDestroyBuffer(g->vma, buf, alloc); });
}

bool MakeOwn(Buffer& b, VkDeviceSize size) {
    SE_FRAME_PART("vk: make buffer");
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = std::max<VkDeviceSize>(size, 16);
    bi.usage = kBufUsage;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateBuffer(g->vma, &bi, &ac, &b.own, &b.ownAlloc, nullptr) != VK_SUCCESS) {
        SE_LOG_ERROR("[vkgl] buffer of {} bytes failed", size);
        return false;
    }
    MemoryTaken(b.ownAlloc, g_site, "small changing buffers");
    return true;
}

// Bytes into the device-local buffer, in command order.
void CopyIntoOwn(Buffer& b, VkDeviceSize offset, VkDeviceSize size, const void* data) {
    if (!size || !data) return;
    g_tally.uploaded += size, ++g_tally.copies;
    EndScope();
    Barrier();
    if (size <= 65536 && (offset % 4) == 0 && (size % 4) == 0) {
        vkCmdUpdateBuffer(Cmd(), b.own, offset, size, data);
    } else {
        Slice s = RingAlloc(size, 16);
        std::memcpy(s.ptr, data, size);
        VkBufferCopy bc{s.offset, offset, size};
        vkCmdCopyBuffer(Cmd(), s.buf, b.own, 1, &bc);
    }
    MarkWritten();
}

// Ring-backed contents in a new slice of this frame.
void Rename(Buffer& b, int cause) {
    Slice s = RingAlloc(std::max<VkDeviceSize>(b.size, 16), 256);
    if (!b.shadow.empty()) std::memcpy(s.ptr, b.shadow.data(), b.shadow.size());
    g_tally.uploaded += b.shadow.size();
    ++g->statRenames[cause];
    g->statRenameBytes[cause] += b.shadow.size();
    b.cur            = s;
    b.ringFrame      = g->frameSerial;
    b.usedSinceWrite = false;
}
}  // namespace

void BufferData(Buffer& b, GLsizeiptr size, const void* data, GLenum usage) {
    b.size       = static_cast<VkDeviceSize>(std::max<GLsizeiptr>(size, 0));
    b.writeFrame = g->frameSerial;
    b.promoted   = false;
    const bool dynamic = usage == GL_STREAM_DRAW || usage == GL_DYNAMIC_DRAW || usage == GL_STREAM_READ ||
                         usage == GL_DYNAMIC_READ || usage == GL_STREAM_COPY || usage == GL_DYNAMIC_COPY;
    if (dynamic && !b.gpuWritten && b.size <= (16ull << 20)) {
        ReleaseOwn(b);
        b.inRing = true;
        b.shadow.assign(b.size, 0);
        if (data) std::memcpy(b.shadow.data(), data, b.size);
        Rename(b, 0);
        return;
    }
    b.inRing = false;
    b.shadow.clear();
    b.shadow.shrink_to_fit();
    ReleaseOwn(b);
    if (!MakeOwn(b, b.size)) return;
    b.cur            = {b.own, 0, nullptr};
    b.usedSinceWrite = false;
    if (data) CopyIntoOwn(b, 0, b.size, data);
}

void BufferSubData(Buffer& b, GLintptr offset, GLsizeiptr size, const void* data) {
    if (!data || size <= 0 || static_cast<VkDeviceSize>(offset + size) > b.size) return;
    b.writeFrame = g->frameSerial;
    if (b.promoted) {  // written again: back to the ring; the device copy goes once the GPU is done with it
        std::memcpy(b.shadow.data() + offset, data, size);
        ReleaseOwn(b);
        b.promoted = false;
        b.inRing   = true;
        ++g->statDemoted;
        Rename(b, 1);
        return;
    }
    if (b.inRing) {
        std::memcpy(b.shadow.data() + offset, data, size);
        if (b.ringFrame == g->frameSerial && !b.usedSinceWrite) std::memcpy(b.cur.ptr + offset, data, size);
        else Rename(b, 1);
        return;
    }
    if (b.own) CopyIntoOwn(b, offset, size, data);
}

void UseBuffer(Buffer& b) {
    if (b.inRing && b.ringFrame != g->frameSerial) {
        Rename(b, 2);  // last frame's slice goes back to the ring
        if (!b.promoteQueued && g->frameSerial - b.writeFrame >= 3) {
            b.promoteQueued = true;
            g->promoteQueue.push_back(&b);
        }
    }
    b.usedSinceWrite = true;
}

void PromoteStableBuffers() {
    for (Buffer* b : g->promoteQueue) {
        b->promoteQueued = false;
        if (!b->inRing || b->gpuWritten || g->frameSerial - b->writeFrame < 3) continue;
        if (!MakeOwn(*b, b->size)) continue;
        CopyIntoOwn(*b, 0, b->shadow.size(), b->shadow.data());
        b->inRing         = false;
        b->promoted       = true;
        b->cur            = {b->own, 0, nullptr};
        b->usedSinceWrite = false;
        ++g->statPromoted;
    }
    g->promoteQueue.clear();
}

// A ring-backed buffer a shader may write: moved into device-local memory first (outside a scope).
void PinForWrite(Buffer& b) {
    b.gpuWritten = true;
    if (b.promoted) {  // already in device memory; the GPU's writes make the CPU copy stale
        b.promoted = false;
        b.shadow.clear();
        b.shadow.shrink_to_fit();
        return;
    }
    if (!b.inRing) return;
    b.inRing = false;
    if (!MakeOwn(b, b.size)) return;
    std::vector<uint8_t> bytes = std::move(b.shadow);
    b.shadow.clear();
    b.cur = {b.own, 0, nullptr};
    CopyIntoOwn(b, 0, bytes.size(), bytes.data());
}

void DestroyBuffer(GLuint name) {
    auto it = g->buffers.find(name);
    if (it == g->buffers.end()) return;
    if (it->second->promoteQueued) std::erase(g->promoteQueue, it->second.get());
    ReleaseOwn(*it->second);
    if (Buffer** at = IndexSlot(g->bufIndex, name, false)) *at = nullptr;
    g->buffers.erase(it);
    ++g->bufferEpoch;
}

Framebuffer* Fb(GLuint name) {
    if (name == 0) return &g->defaultFb;
    auto it = g->framebuffers.find(name);
    return it == g->framebuffers.end() ? nullptr : it->second.get();
}

VertexArray* Vao(GLuint name) {
    auto it = g->vaos.find(name);
    return it == g->vaos.end() ? nullptr : it->second.get();
}

}  // namespace se::vkgl
#endif
