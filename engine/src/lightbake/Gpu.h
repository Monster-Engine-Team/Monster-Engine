#pragma once
// The graphics card without a window: buffers, compute programs, and the tree rays are traced in.
// One thing at a time: every call waits for the card to finish it.
#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace se::bake::gpu {

class Gpu {
   public:
    explicit Gpu(bool checked);  // `checked`: with the validation layers. Throws std::runtime_error
    ~Gpu();
    Gpu(const Gpu&)            = delete;
    Gpu& operator=(const Gpu&) = delete;

    struct Buffer {
        VkBuffer       buffer  = VK_NULL_HANDLE;
        VkDeviceMemory memory  = VK_NULL_HANDLE;
        uint64_t       address = 0, bytes = 0;
    };
    Buffer Make(uint64_t bytes);  // contents undefined; freed with the Gpu, or by Free
    void   Free(Buffer& buffer);
    void   Write(const Buffer& to, const void* from, uint64_t bytes);
    void   Read(const Buffer& from, void* to, uint64_t bytes);
    void   Clear(const Buffer& buffer, uint64_t bytes);

    template <class T>
    Buffer Make(const std::vector<T>& values) {
        return Make(std::span<const T>(values));
    }
    template <class T>
    Buffer Make(std::span<const T> values) {
        const uint64_t bytes = values.size() * sizeof(T);
        Buffer         b     = Make(bytes);
        if (bytes) Write(b, values.data(), bytes);
        return b;
    }

    struct Triangles {
        uint64_t positions = 0, indices = 0;  // vec3 and three uint each, 4 more bytes a triangle
        uint32_t vertices = 0, solid = 0, holed = 0;
    };
    uint64_t Tree(const Triangles& triangles);  // geometry 0 the solid ones, 1 those with holes

    struct Program {
        VkPipelineLayout layout   = VK_NULL_HANDLE;
        VkPipeline       pipeline = VK_NULL_HANDLE;
    };
    Program Load(std::span<const uint32_t> spirv, uint32_t pushBytes);
    double  Run(const Program& program, const void* push, uint32_t pushBytes, uint32_t groups);  // seconds it took on the card

    int Complaints() const {
        return complaints_;
    }

   private:
    struct Data;
    std::unique_ptr<Data> data_;
    int                   complaints_ = 0;

    void Submit();
};

}  // namespace se::bake::gpu
