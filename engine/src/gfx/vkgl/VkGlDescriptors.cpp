// What a program reads and writes, as GL's state has it bound at a draw or a dispatch, in the one descriptor set a program has.
#if SE_HAS_VULKAN
#include <algorithm>
#include <cstring>

#include "VkGlCore.h"

namespace se::vkgl {

namespace {

GLuint UnitTexture(int unit, VkImageViewType type) {
    if (unit < 0 || unit >= kMaxUnits) return 0;
    const State::Unit& u = g->st.units[unit];
    switch (type) {
        case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return u.tex2DArray;
        case VK_IMAGE_VIEW_TYPE_3D: return u.tex3D;
        case VK_IMAGE_VIEW_TYPE_CUBE: return u.texCube;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: return u.texCubeArray;
        default: return u.tex2D;
    }
}

VkDescriptorSet AllocSet(VkDescriptorSetLayout layout) {
    FrameRes& f = Frame();
    for (;;) {
        if (f.descPoolCur < f.descPools.size()) {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool     = f.descPools[f.descPoolCur];
            ai.descriptorSetCount = 1;
            ai.pSetLayouts        = &layout;
            VkDescriptorSet set   = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(g->dev, &ai, &set) == VK_SUCCESS) return set;
            ++f.descPoolCur;
            continue;
        }
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2048},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1024},
        };
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets       = 2048;
        pi.poolSizeCount = 4;
        pi.pPoolSizes    = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(g->dev, &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
        f.descPools.push_back(pool);
        f.descPoolCur = f.descPools.size() - 1;
    }
}

// A program's resources as they are bound now, in the order of its set.
struct Bindings {
    std::vector<VkDescriptorImageInfo>  images;
    std::vector<VkDescriptorBufferInfo> buffers;
    std::vector<uint32_t>               offsets;
    uint64_t                            hash = 0;

    bool                                tracked = false;  // g_waits is told what the command touches

    void Start(const Program& p);
    bool Gather(const Program& p);  // false: a storage image without a picture, the command cannot run

private:
    template <class T>
    void Mix(T v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof v);
        hash = (hash ^ bits) * 1099511628211ull;
    }
    void Add(const VkDescriptorImageInfo& image);
    void Add(const VkDescriptorBufferInfo& buffer, VkDeviceSize offset);
    void Sampled(const Resource& r, int slot);
    bool Stored(const Resource& r, int slot);
    void Block(const Resource& r, int slot);
    template <class T, class... P>
    void Touch(const Resource& r, T& track, const P&... part) const;
};

void Bindings::Start(const Program& p) {
    images.clear();
    buffers.clear();
    offsets.clear();
    tracked = WaitsTracked();
    hash    = 1469598103934665603ull;
    Mix(p.setLayout);
}

template <class T, class... P>
void Bindings::Touch(const Resource& r, T& track, const P&... part) const {
    if (!tracked) return;
    constexpr std::pair<VkShaderStageFlagBits, Use> kUseOf[] = {
        {VK_SHADER_STAGE_VERTEX_BIT, Use::Vertex}, {VK_SHADER_STAGE_FRAGMENT_BIT, Use::Fragment}, {VK_SHADER_STAGE_COMPUTE_BIT, Use::Compute}};
    for (const auto& [stage, use] : kUseOf) {
        if (r.writtenIn & stage) g_waits.Write(track, part..., use);
        else if (r.stages & stage) g_waits.Read(track, part..., use);
    }
}

void Bindings::Add(const VkDescriptorImageInfo& image) {
    images.push_back(image);
    Mix(image.imageView);
    Mix(image.sampler);
}

void Bindings::Add(const VkDescriptorBufferInfo& buffer, VkDeviceSize offset) {
    buffers.push_back(buffer);
    offsets.push_back(static_cast<uint32_t>(offset));
    Mix(buffer.buffer);
    Mix(buffer.range);
}

void Bindings::Sampled(const Resource& r, int slot) {
    const GLuint n = UnitTexture(slot, r.viewType);
    Texture*     t = n ? Tex(n) : nullptr;
    if (!t || !t->image || (r.shadow && !t->fmt.depth) || (r.viewType == VK_IMAGE_VIEW_TYPE_CUBE && t->layers < 6)) t = Tex(Dummy(r.viewType, r.shadow));
    const GLuint sampler = slot >= 0 && slot < kMaxUnits ? g->st.units[slot].sampler : 0;
    Add({SamplerFor(*t, r.shadow, sampler), SampleView(*t, r.viewType), VK_IMAGE_LAYOUT_GENERAL});
    const uint32_t first = static_cast<uint32_t>(std::max(t->baseLevel, 0)), last = static_cast<uint32_t>(std::max(t->maxLevel, 0));
    Touch(r, t->track, Part{.level = first, .levels = last >= first ? last - first + 1 : 1});
}

bool Bindings::Stored(const Resource& r, int slot) {
    VkDescriptorImageInfo ii{VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
    const State::ImageUnit none;
    const State::ImageUnit& unit = slot >= 0 && slot < kMaxImageUnits ? g->st.images[slot] : none;
    if (Texture* t = unit.tex ? Tex(unit.tex) : nullptr) {
        const bool      is3  = t->target == GL_TEXTURE_3D;
        const uint32_t  level = static_cast<uint32_t>(unit.level);
        VkImageViewType type = r.viewType;
        uint32_t        base = 0, count = 1;
        if (type == VK_IMAGE_VIEW_TYPE_3D && !is3) type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        else if (type == VK_IMAGE_VIEW_TYPE_3D) count = 1;
        else if (unit.layered) count = is3 ? std::max(t->depth >> level, 1u) : t->layers;
        else base = static_cast<uint32_t>(unit.layer);
        ii.imageView = View(*t, type, level, 1, base, count, FormatFor(unit.format).vk);
        Touch(r, t->track, is3 ? Part{.level = level, .levels = 1} : Part{level, 1, base, count});
    }
    if (!ii.imageView) {
        LogOnce("image unit " + std::to_string(slot) + " empty for " + r.name + ": dispatch skipped");
        return false;
    }
    Add(ii);
    return true;
}

void Bindings::Block(const Resource& r, int slot) {
    const State::Indexed  none;
    const State::Indexed& at = slot < 0 || slot >= kMaxBufferSlots ? none : r.kind == ResKind::Ubo ? g->st.ubo[slot] : g->st.ssbo[slot];
    Buffer*               b  = at.buf ? Buf(at.buf) : nullptr;
    if (!b || !b->cur.buf) {
        const Slice zeros = RingAlloc(256, 256);
        std::memset(zeros.ptr, 0, 256);
        Add({zeros.buf, 0, 256}, zeros.offset);
        return;
    }
    VkDeviceSize range = std::max<VkDeviceSize>(at.size > 0 ? static_cast<VkDeviceSize>(at.size) : b->size - at.offset, 4);
    if (r.kind == ResKind::Ubo) range = std::min<VkDeviceSize>(range, g->props.limits.maxUniformBufferRange);
    Add({b->cur.buf, 0, range}, b->cur.offset + at.offset);
    if (b->own) Touch(r, b->track);  // (a ring's slice is written before the commands run)
}

bool Bindings::Gather(const Program& p) {
    for (const Resource& r : p.resources) {
        for (uint32_t e = 0; e < r.count; ++e) {
            switch (r.kind) {
                case ResKind::Sampler: Sampled(r, r.slot[e]); break;
                case ResKind::Image:
                    if (!Stored(r, r.slot[e])) return false;
                    break;
                case ResKind::Ubo:
                case ResKind::Ssbo: Block(r, r.slot[e]); break;
                case ResKind::DefaultBlock: Add({p.uploaded.buf, 0, std::max<VkDeviceSize>(p.uniforms.size(), 16)}, p.uploaded.offset); break;
            }
        }
    }
    return true;
}

// The frame's set with these bindings, made if there is none.
VkDescriptorSet SetWith(const Program& p, const Bindings& now) {
    FrameRes& f = Frame();
    if (auto it = f.sets.find(now.hash); it != f.sets.end()) return it->second;
    const VkDescriptorSet set = AllocSet(p.setLayout);
    if (!set) return VK_NULL_HANDLE;
    std::vector<VkWriteDescriptorSet> writes;
    const VkDescriptorImageInfo*      image  = now.images.data();
    const VkDescriptorBufferInfo*     buffer = now.buffers.data();
    for (const Resource& r : p.resources) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet          = set;
        w.dstBinding      = r.binding;
        w.descriptorCount = r.count;
        w.descriptorType  = r.type;
        if (r.kind == ResKind::Sampler || r.kind == ResKind::Image) w.pImageInfo = image, image += r.count;
        else w.pBufferInfo = buffer, buffer += r.count;
        writes.push_back(w);
    }
    vkUpdateDescriptorSets(g->dev, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return f.sets[now.hash] = set;
}

}  // namespace

// Buffers the program reads, brought up to date before any scope starts (a move into device memory
// records a copy, which cannot happen inside a scope).
void Prepare(Program& p) {
    ++p.uses;
    for (const Resource& r : p.resources) {
        if (r.kind == ResKind::Sampler) Dummy(r.viewType, r.shadow);  // made (an upload) before the scope, if new
        if (r.kind != ResKind::Ubo && r.kind != ResKind::Ssbo) continue;
        for (int slot : r.slot) {
            if (slot < 0 || slot >= kMaxBufferSlots) continue;
            const State::Indexed& ix = r.kind == ResKind::Ubo ? g->st.ubo[slot] : g->st.ssbo[slot];
            Buffer* b = ix.buf ? Buf(ix.buf) : nullptr;
            if (!b) continue;
            if (r.kind == ResKind::Ssbo) PinForWrite(*b);
            UseBuffer(*b);
        }
    }
    if (p.defaultBlock >= 0 && (p.uniformsDirty || p.uploadedFrame != g->frameSerial)) {
        Slice s = RingAlloc(p.uniforms.size(), g->props.limits.minUniformBufferOffsetAlignment);
        if (s.ptr) std::memcpy(s.ptr, p.uniforms.data(), p.uniforms.size());
        p.uploaded      = s;
        p.uploadedFrame = g->frameSerial;
        p.uniformsDirty = false;
    }
}

bool BindDescriptors(Program& p, VkPipelineBindPoint point) {
    if (p.resources.empty()) return true;
    static Bindings now;
    now.Start(p);
    if (!now.Gather(p)) return false;
    const VkDescriptorSet set = SetWith(p, now);
    if (!set) return false;
    // The same set with the same offsets, already bound in this command buffer: nothing to do.
    struct Bound {
        uint64_t              submit = 0;
        VkPipelineLayout      layout = VK_NULL_HANDLE;
        VkDescriptorSet       set    = VK_NULL_HANDLE;
        std::vector<uint32_t> offsets;
    };
    static Bound bound[2];
    Bound&       b = bound[point == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0];
    if (b.submit == g->submitSerial && b.layout == p.layout && b.set == set && b.offsets == now.offsets) return true;
    vkCmdBindDescriptorSets(Cmd(), point, p.layout, 0, 1, &set, static_cast<uint32_t>(now.offsets.size()), now.offsets.data());
    b.submit  = g->submitSerial;
    b.layout  = p.layout;
    b.set     = set;
    b.offsets = now.offsets;
    return true;
}

}  // namespace se::vkgl
#endif
