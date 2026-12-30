#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "engine/renderer/BufferParking.h"

namespace se {

// Vertex Buffer Layout
enum class ShaderDataType {
    None = 0,
    Float,
    Float2,
    Float3,
    Float4,
    Mat3,
    Mat4,
    Int,
    Int2,
    Int3,
    Int4,
    Bool
};

struct BufferElement {
    std::string    Name;
    ShaderDataType Type;
    uint32_t       Size;
    uint32_t       Offset;
    bool           Normalized;
    uint32_t       InstanceDivisor = 0;  // 0 = per-vertex, 1+ = per-N-instances

    BufferElement() = default;
    BufferElement(ShaderDataType type, const std::string& name, bool normalized = false);
    BufferElement(ShaderDataType type, const std::string& name, uint32_t instanceDivisor);

    uint32_t GetComponentCount() const;
};

class BufferLayout {
   public:
    BufferLayout() = default;
    BufferLayout(const std::initializer_list<BufferElement>& elements);

    uint32_t GetStride() const {
        return stride_;
    }
    const std::vector<BufferElement>& GetElements() const {
        return elements_;
    }

    std::vector<BufferElement>::iterator begin() {
        return elements_.begin();
    }
    std::vector<BufferElement>::iterator end() {
        return elements_.end();
    }
    std::vector<BufferElement>::const_iterator begin() const {
        return elements_.begin();
    }
    std::vector<BufferElement>::const_iterator end() const {
        return elements_.end();
    }

   private:
    void CalculateOffsetsAndStride();

   private:
    std::vector<BufferElement> elements_;
    uint32_t                   stride_ = 0;
};

// Vertex Buffer
class VertexBuffer {
   public:
    VertexBuffer(const void* vertices, uint32_t size);
    VertexBuffer(uint32_t size);  // Dynamic buffer
    ~VertexBuffer();

    void Bind() const;
    void Unbind() const;

    void SetData(const void* data, uint32_t size);

    const BufferLayout& GetLayout() const {
        return layout_;
    }
    void SetLayout(const BufferLayout& layout) {
        layout_ = layout;
    }

    // Whether its vertices change after it is made (made by size, or given new data since): what
    // changes is never made cluster geometry (AutoClusters.h).
    bool IsDynamic() const { return dynamic_; }
    // The GPU buffer's name, its contents there to be read (Wake).
    uint32_t GetId() const {
        Wake();
        return rendererId_;
    }
    uint32_t GetSize() const { return size_; }
    // A copy of the vertices it was made with, kept while AutoClusters may still want them (null:
    // none, or let go). ReleaseCpuCopy lets it go.
    const std::vector<uint8_t>* CpuCopy() const { return cpu_.empty() ? nullptr : &cpu_; }
    void ReleaseCpuCopy() { std::vector<uint8_t>().swap(cpu_); }
    std::vector<uint8_t> TakeCpuCopy() { return std::exchange(cpu_, {}); }

    // (BufferParking) Its contents leave the GPU; Wake, before they are read there, brings them back for good.
    void Park(CacheBlob bytes) {
        if (!dynamic_ && !parked_.Parked() && !parked_.CameBack()) parked_.Park(rendererId_, std::move(bytes));
    }
    void Wake() const {
        if (parked_.Parked()) parked_.CallBack(rendererId_);
    }

   private:
    uint32_t             rendererId_;
    BufferLayout         layout_;
    uint32_t             size_    = 0;
    bool                 dynamic_ = false;
    std::vector<uint8_t> cpu_;
    mutable ParkedBytes  parked_;
};

// Index Buffer
class IndexBuffer {
   public:
    IndexBuffer(const uint32_t* indices, uint32_t count);
    ~IndexBuffer();

    void Bind() const;
    void Unbind() const;

    uint32_t GetCount() const {
        return count_;
    }
    uint32_t GetId() const {  // as VertexBuffer::GetId
        Wake();
        return rendererId_;
    }
    // The indices it was made with, kept as VertexBuffer::CpuCopy is (null: none, or let go).
    const std::vector<uint32_t>* CpuCopy() const { return cpu_.empty() ? nullptr : &cpu_; }
    void ReleaseCpuCopy() { std::vector<uint32_t>().swap(cpu_); }
    std::vector<uint32_t> TakeCpuCopy() { return std::exchange(cpu_, {}); }
    void Park(CacheBlob bytes) {  // as VertexBuffer's
        if (!parked_.Parked() && !parked_.CameBack()) parked_.Park(rendererId_, std::move(bytes));
    }
    void Wake() const {
        if (parked_.Parked()) parked_.CallBack(rendererId_);
    }

   private:
    uint32_t              rendererId_;
    uint32_t              count_;
    std::vector<uint32_t> cpu_;
    mutable ParkedBytes   parked_;
};

}  // namespace se