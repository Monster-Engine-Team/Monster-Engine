// Textures and samplers for the GL-on-Vulkan backend.
#if SE_HAS_VULKAN
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "VkGlCore.h"
#include "engine/Log.h"
#include "engine/perf/FrameLog.h"

namespace se::vkgl {

namespace {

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

// SE_VK_IMAGE_USES=0: every image is made for every use its format allows.
bool UsesFollowed() {
    static const bool on = [] { const char* v = std::getenv("SE_VK_IMAGE_USES"); return !v || v[0] != '0'; }();
    return on;
}

struct ImageSize {
    uint32_t w, h, d, layers, levels;
};

VkImageCreateInfo ImageInfo(const Texture& t, GLenum target, const FormatInfo& fmt, const ImageSize& size) {
    const bool cube = target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_CUBE_MAP_ARRAY;
    const bool is3d = target == GL_TEXTURE_3D;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType   = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format      = fmt.vk;
    ci.extent      = {std::max(size.w, 1u), std::max(size.h, 1u), is3d ? std::max(size.d, 1u) : 1u};
    ci.mipLevels   = size.levels;
    ci.arrayLayers = is3d ? 1 : std::max(size.layers, 1u);
    ci.samples     = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ci.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkFormatFeatureFlags feats = Features(fmt.vk);
    const bool                 all   = !UsesFollowed();
    if (fmt.depth) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if ((all || t.drawnInto) && (feats & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((all || t.stored) && !fmt.depth && (feats & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (all || t.storedAs != VK_FORMAT_UNDEFINED) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    if (cube && ci.arrayLayers % 6 == 0 && size.w == size.h) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (is3d && (all || t.drawnInto)) ci.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return ci;
}

VmaAllocationCreateInfo ImageMemory(const VkImageCreateInfo& ci, const FormatInfo& fmt) {
    constexpr uint64_t kLarge = 1024 * 1024, kLargeTarget = 512 * 512;  // texels
    const uint64_t     texels = static_cast<uint64_t>(ci.extent.width) * ci.extent.height * (UsesFollowed() ? ci.extent.depth : 1u);
    const bool         target = ci.usage & ((UsesFollowed() ? VK_IMAGE_USAGE_STORAGE_BIT : 0u) | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (texels >= kLarge || (target && texels >= kLargeTarget)) ac.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    // (Heard for an allocation of its own; what shares a block has the default, 0.5.) What is drawn into and the volumes are
    // touched all over in every frame; of a compressed picture, read from a file, a frame wants a part.
    constexpr float kDrawnInto = 1.0f, kFromFile = 0.25f;
    ac.priority = fmt.block ? kFromFile : kDrawnInto;
    return ac;
}

void NameImage(VkImage image, const std::string& name) {
    if (!g->SetDebugUtilsObjectNameEXT || name.empty()) return;
    VkDebugUtilsObjectNameInfoEXT ni{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    ni.objectType   = VK_OBJECT_TYPE_IMAGE;
    ni.objectHandle = reinterpret_cast<uint64_t>(image);
    ni.pObjectName  = name.c_str();
    g->SetDebugUtilsObjectNameEXT(g->dev, &ni);
}

// What the texture's image holds, into one of the same size with other levels, layers or uses.
void CopyLevels(Texture& t, VkImage to, const ImageSize& size, bool is3d) {
    std::vector<VkImageCopy> regions;
    const uint32_t lv = std::min(t.levels, size.levels), ly = std::min(t.layers, size.layers);
    for (uint32_t l = 0; l < lv; ++l) {
        VkImageCopy rc{};
        rc.srcSubresource = {t.fmt.aspect, l, 0, is3d ? 1u : ly};
        rc.dstSubresource = rc.srcSubresource;
        rc.extent = {std::max(size.w >> l, 1u), std::max(size.h >> l, 1u), is3d ? std::max(size.d >> l, 1u) : 1u};
        regions.push_back(rc);
    }
    EndScope();
    g_waits.Read(t.track, {}, Use::Copy);
    BeforeCopy();
    vkCmdCopyImage(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(regions.size()),
                   regions.data());
    MarkWritten();  // (the new image has no track yet: the next command waits for all)
}

// Framebuffers holding this texture see a new image.
void TellFramebuffers(const Texture& t) {
    for (auto& [n, fb] : g->framebuffers) {
        for (auto& a : fb->color)
            if (a.tex && Tex(a.tex) == &t) fb->generation++;
        if (fb->depth.tex && Tex(fb->depth.tex) == &t) fb->generation++;
    }
    if (g->backColor && (Tex(g->backColor) == &t || Tex(g->backDepth) == &t)) g->defaultFb.generation++;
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
    if (t.storedAs == fmt.vk) t.storedAs = VK_FORMAT_UNDEFINED;
    const ImageSize               size{w, h, d, std::max(layers, 1u), levels};
    const bool                    is3d  = target == GL_TEXTURE_3D;
    const VkImageCreateInfo       ci    = ImageInfo(t, target, fmt, size);
    const VmaAllocationCreateInfo ac    = ImageMemory(ci, fmt);
    VkImage                       img   = VK_NULL_HANDLE;
    VmaAllocation                 alloc = nullptr;
    if (const VkResult r = vmaCreateImage(g->vma, &ci, &ac, &img, &alloc, nullptr); r != VK_SUCCESS) {
        SE_LOG_ERROR("[vkgl] image {}x{}x{} format {} failed: {}", w, h, d, static_cast<int>(fmt.vk), static_cast<int>(r));
        return false;
    }
    MemoryTaken(alloc, g_site, "backbuffer");
    NameImage(img, t.name);
    Transition(img, fmt.aspect);
    if (t.image && t.fmt.vk == fmt.vk && t.width == w && t.height == h && t.depth == d) CopyLevels(t, img, size, is3d);
    ReleaseImage(t);
    t.image  = img;
    t.alloc  = alloc;
    t.fmt    = fmt;
    t.width  = w;
    t.height = h;
    t.depth  = is3d ? d : 1;
    t.layers = is3d ? 1 : size.layers;
    t.levels = levels;
    t.track  = PictureTrack::Of(t.levels, t.layers);
    if (!t.target) t.target = target;
    TellFramebuffers(t);
    return true;
}

void MakeAnew(Texture& t) {
    if (t.image && UsesFollowed()) CreateImage(t, t.target, t.fmt, t.width, t.height, t.depth, t.layers, t.levels);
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
    g_tally.textureBytes += bytes, ++g_tally.textureCopies;
    ConvertIn(static_cast<const uint8_t*>(data), format, type, g->st.unpackAlignment, w, h, d * layerCount, t.fmt, s.ptr);
    EndScope();
    g_waits.Write(t.track, Part{level, 1, layer, layerCount}, Use::Copy);
    BeforeCopy();
    VkBufferImageCopy bc{};
    bc.bufferOffset      = s.offset;
    bc.imageSubresource  = {t.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, level, layer, layerCount};
    bc.imageOffset       = {x, y, z};
    bc.imageExtent       = {w, h, d};
    vkCmdCopyBufferToImage(Cmd(), s.buf, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    AfterCopy();
}

}  // namespace

// --- textures ------------------------------------------------------------------------------------

namespace {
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
void UploadBlocks(Texture& t, const BlockRegion& at, size_t size, const void* data, Buffer* unpack = nullptr) {
    if ((!data && !unpack) || !t.image || at.w == 0 || at.h == 0 || at.layers == 0 || size == 0) return;
    if (at.level >= t.levels || at.layer >= t.layers || at.layers > t.layers - at.layer) {
        LogOnce("compressed upload outside its texture's levels or layers skipped");
        return;
    }
    const size_t need = static_cast<size_t>((at.w + 3) / 4) * ((at.h + 3) / 4) * t.fmt.block * at.layers;
    if (size < need) {
        LogOnce("compressed upload smaller than its blocks skipped");
        return;
    }
    Slice s;
    if (unpack) {
        // With an unpack buffer even a null pointer denotes a valid byte offset.
        const VkDeviceSize offset = reinterpret_cast<uintptr_t>(data);
        if (offset > unpack->size || need > unpack->size - offset || offset % t.fmt.block != 0) {
            LogOnce("invalid compressed pixel unpack buffer range or block alignment");
            return;
        }
        UseBuffer(*unpack);
        s = unpack->cur;
        if (!s.buf) return;
        s.offset += offset;
    } else {
        s = RingAlloc(need, 16);
        if (!s.ptr) return;
        std::memcpy(s.ptr, data, need);
        g_tally.uploaded += need;
    }
    ++g_tally.copies;
    g_tally.textureBytes += need, ++g_tally.textureCopies;
    EndScope();
    if (unpack && unpack->own) g_waits.Read(unpack->track, Use::Copy);
    g_waits.Write(t.track, Part{at.level, 1, at.layer, at.layers}, Use::Copy);
    BeforeCopy();
    VkBufferImageCopy bc{};
    bc.bufferOffset     = s.offset;
    bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, at.level, at.layer, at.layers};
    bc.imageOffset      = {at.x, at.y, 0};
    bc.imageExtent      = {at.w, at.h, 1};
    vkCmdCopyBufferToImage(Cmd(), s.buf, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    AfterCopy();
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

void CompressedTexSubImage(Texture& t, GLenum target, const BlockRegion& at, GLsizei size, const void* data, Buffer* unpack) {
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_2D_ARRAY) {
        LogOnce("compressed texture target " + std::to_string(target) + " not supported");
        return;
    }
    if (!t.image || !t.fmt.block || size <= 0) return;
    UploadBlocks(t, at, static_cast<size_t>(size), data, unpack);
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
    for (uint32_t l = 1; l < last; ++l) {
        EndScope();
        g_waits.Read(t.track, Part{.level = l - 1, .levels = 1}, Use::Copy);
        g_waits.Write(t.track, Part{.level = l, .levels = 1}, Use::Copy);
        BeforeCopy();
        VkImageBlit bl{};
        bl.srcSubresource = {t.fmt.aspect, l - 1, 0, t.layers};
        bl.srcOffsets[1]  = {static_cast<int32_t>(std::max(t.width >> (l - 1), 1u)), static_cast<int32_t>(std::max(t.height >> (l - 1), 1u)),
                             static_cast<int32_t>(std::max(t.depth >> (l - 1), 1u))};
        bl.dstSubresource = {t.fmt.aspect, l, 0, t.layers};
        bl.dstOffsets[1]  = {static_cast<int32_t>(std::max(t.width >> l, 1u)), static_cast<int32_t>(std::max(t.height >> l, 1u)),
                             static_cast<int32_t>(std::max(t.depth >> l, 1u))};
        vkCmdBlitImage(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                       linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        AfterCopy();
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

void UseAsTarget(GLuint name) {
    Texture* t = name ? Tex(name) : nullptr;
    if (!t || t->drawnInto) return;
    t->drawnInto = true;
    if (!t->fmt.depth) MakeAnew(*t);
}

void UseAsStored(GLuint name, VkFormat format) {
    Texture* t = name ? Tex(name) : nullptr;
    if (!t) return;
    const bool other = format != VK_FORMAT_UNDEFINED && format != t->fmt.vk;
    if (t->stored && (!other || t->storedAs != VK_FORMAT_UNDEFINED)) return;
    t->stored = true;
    if (other) t->storedAs = format;
    MakeAnew(*t);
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
std::atomic<float> surfaceLodBias{0.0f};

VkSampler MakeSampler(const Texture& t, bool shadow, float bias) {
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
        if (mipped) ci.mipLodBias += bias;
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

void SetSurfaceLodBias(float bias) { surfaceLodBias.store(bias, std::memory_order_relaxed); }

VkSampler SamplerFor(const Texture& t, bool shadow, GLuint samplerObject) {
    if (samplerObject) LogOnce("sampler objects are not supported; the texture's own settings are used");
    Texture::SamplerCache& c = t.smpCache[shadow ? 1 : 0];
    const float bias = surfaceLodBias.load(std::memory_order_relaxed);
    if (c.sampler && c.bias == bias && c.kind == t.fmt.kind && std::memcmp(&c.from, &t.sampler, sizeof(SamplerState)) == 0) return c.sampler;
    c.sampler = MakeSampler(t, shadow, bias);
    c.bias    = bias;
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
    g_waits.Read(t.track, Part{level, 1, t.target == GL_TEXTURE_3D ? 0u : layer, 1}, Use::Copy);
    BeforeCopy();
    VkImageAspectFlags aspect = t.fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkBufferImageCopy bc{};
    bc.imageSubresource = {aspect, level, t.target == GL_TEXTURE_3D ? 0u : layer, 1};
    bc.imageOffset      = {x, y, t.target == GL_TEXTURE_3D ? static_cast<int32_t>(layer) : 0};
    bc.imageExtent      = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    vkCmdCopyImageToBuffer(Cmd(), t.image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &bc);
    AfterCopy();
    Flush(true);
    vmaInvalidateAllocation(g->vma, alloc, 0, VK_WHOLE_SIZE);
    ConvertOut(static_cast<const uint8_t*>(info.pMappedData), t.fmt, format, type, packAlignment, static_cast<uint32_t>(w), static_cast<uint32_t>(h), static_cast<uint8_t*>(dst));
    DeferDelete([buf, alloc]() { vmaDestroyBuffer(g->vma, buf, alloc); });
}

void CopyImage(Texture& src, GLint srcLevel, GLint sx, GLint sy, GLint sz, Texture& dst, GLint dstLevel, GLint dx,
               GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei d) {
    if (g->tracing) Trace("copy %s level %d -> %s level %d, %dx%dx%d", TexDesc(NameOf(src)).c_str(), srcLevel, TexDesc(NameOf(dst)).c_str(), dstLevel, w, h, d);
    if (!src.image || !dst.image) return;
    const bool s3 = src.target == GL_TEXTURE_3D, d3 = dst.target == GL_TEXTURE_3D;
    VkImageCopy rc{};
    rc.srcSubresource = {src.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, static_cast<uint32_t>(srcLevel),
                         s3 ? 0u : static_cast<uint32_t>(sz), s3 ? 1u : static_cast<uint32_t>(d)};
    rc.srcOffset      = {sx, sy, s3 ? sz : 0};
    rc.dstSubresource = {dst.fmt.aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, static_cast<uint32_t>(dstLevel),
                         d3 ? 0u : static_cast<uint32_t>(dz), d3 ? 1u : static_cast<uint32_t>(d)};
    rc.dstOffset      = {dx, dy, d3 ? dz : 0};
    rc.extent         = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), (s3 && d3) ? static_cast<uint32_t>(d) : 1u};
    const auto part = [](const VkImageSubresourceLayers& s) { return Part{s.mipLevel, 1, s.baseArrayLayer, s.layerCount}; };
    EndScope();
    g_waits.Read(src.track, part(rc.srcSubresource), Use::Copy);
    g_waits.Write(dst.track, part(rc.dstSubresource), Use::Copy);
    BeforeCopy();
    vkCmdCopyImage(Cmd(), src.image, VK_IMAGE_LAYOUT_GENERAL, dst.image, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
    AfterCopy();
}

void BlitImage(const Attachment& src, const GLint (&from)[4], const Attachment& dst, const GLint (&to)[4], bool linear) {
    Texture *s = Tex(src.tex), *d = Tex(dst.tex);
    if (!s || !d || !s->image || !d->image || s->fmt.depth || d->fmt.depth) return;
    if (from[0] == from[2] || from[1] == from[3] || to[0] == to[2] || to[1] == to[3]) return;
    if (g->tracing) Trace("blit %s -> %s", TexDesc(NameOf(*s)).c_str(), TexDesc(NameOf(*d)).c_str());
    const auto layers = [](const Attachment& a) {
        return VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32_t>(a.level), static_cast<uint32_t>(a.layer), 1};
    };
    VkImageBlit blit{};
    blit.srcSubresource = layers(src), blit.dstSubresource = layers(dst);
    blit.srcOffsets[0] = {from[0], from[1], 0}, blit.srcOffsets[1] = {from[2], from[3], 1};
    blit.dstOffsets[0] = {to[0], to[1], 0}, blit.dstOffsets[1] = {to[2], to[3], 1};
    EndScope();
    g_waits.Read(s->track, Part{blit.srcSubresource.mipLevel, 1, blit.srcSubresource.baseArrayLayer, 1}, Use::Copy);
    g_waits.Write(d->track, Part{blit.dstSubresource.mipLevel, 1, blit.dstSubresource.baseArrayLayer, 1}, Use::Copy);
    BeforeCopy();
    vkCmdBlitImage(Cmd(), s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    AfterCopy();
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
