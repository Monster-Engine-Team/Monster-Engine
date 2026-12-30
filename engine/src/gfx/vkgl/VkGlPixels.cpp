// GL's texture formats as Vulkan's, and pixels between client memory and the texels an image holds.
#if SE_HAS_VULKAN
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "VkGlCore.h"
#include "engine/Log.h"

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

VkFormatFeatureFlags Features(VkFormat f) {
    static std::unordered_map<int, VkFormatFeatureFlags> cache;
    auto it = cache.find(static_cast<int>(f));
    if (it != cache.end()) return it->second;
    VkFormatProperties p{};
    vkGetPhysicalDeviceFormatProperties(g->phys, f, &p);
    return cache[static_cast<int>(f)] = p.optimalTilingFeatures;
}

namespace {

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

}  // namespace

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

void ConvertOut(const uint8_t* src, const FormatInfo& fmt, GLenum format, GLenum type, GLint align, uint32_t w, uint32_t h, uint8_t* dst) {
    // D24S8 copies out only the depth aspect: packed into 32 bits with the top byte undefined.
    const VkFormat from   = fmt.vk == VK_FORMAT_D24_UNORM_S8_UINT ? VK_FORMAT_X8_D24_UNORM_PACK32 : fmt.vk;
    const size_t   pb     = ClientPixelBytes(format, type);
    const size_t   stride = (w * pb + align - 1) / align * align;
    const bool     rgba8  = from == VK_FORMAT_R8G8B8A8_UNORM && type == GL_UNSIGNED_BYTE;
    for (uint32_t r = 0; r < h; ++r) {
        const uint8_t* s = src + static_cast<size_t>(r) * w * fmt.texelBytes;
        uint8_t*       o = dst + r * stride;
        if (rgba8 && format == GL_RGBA) std::memcpy(o, s, static_cast<size_t>(w) * 4);
        else if (rgba8 && format == GL_RGB)
            for (uint32_t c = 0; c < w; ++c) { o[3 * c] = s[4 * c]; o[3 * c + 1] = s[4 * c + 1]; o[3 * c + 2] = s[4 * c + 2]; }
        else
            for (uint32_t c = 0; c < w; ++c) {
                double v[4];
                DecodeTexel(s + static_cast<size_t>(c) * fmt.texelBytes, from, v);
                EncodeClient(o + c * pb, format, type, v);
            }
    }
}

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

}  // namespace se::vkgl
#endif
