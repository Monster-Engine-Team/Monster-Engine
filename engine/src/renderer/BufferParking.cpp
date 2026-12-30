#include "engine/renderer/BufferParking.h"

#include <glad/glad.h>

#include <chrono>
#include <cstdlib>
#include <mutex>
#include <utility>

#include "engine/Log.h"
#include "engine/core/ThreadPool.h"
#include "engine/renderer/Buffer.h"

namespace se {

namespace {

constexpr uint32_t kVersion  = 1;
constexpr size_t   kSmallest = 16 * 1024;  // bytes: below it the file would cost more than the memory

struct Waiting {
    std::weak_ptr<VertexBuffer> vertices;
    std::weak_ptr<IndexBuffer>  indices;
    std::shared_ptr<const void> owner;  // of `data`
    const void*                 data = nullptr;
    size_t                      size = 0;
};

std::mutex           g_lock;  // of g_waiting
std::vector<Waiting> g_waiting;
BufferParking::Totals g_totals;  // the render thread's

// Runs on a worker: the bytes in the cache, written there if they were not.
CacheBlob ToDisk(const Waiting& w) {
    const uint64_t key  = Hash64(w.data, w.size);
    CacheBlob      blob = DiskCache::Open("buffer", kVersion, key);
    if (!blob && DiskCache::Write("buffer", kVersion, key, w.data, w.size)) blob = DiskCache::Open("buffer", kVersion, key);
    return blob;
}

// The buffer's contents, the binding left as it was.
void SetContents(uint32_t buffer, size_t size, const void* data) {
    GLint before = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &before);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(size), data, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(before));
}

void Wait(Waiting w) {
    std::lock_guard<std::mutex> g(g_lock);
    g_waiting.push_back(std::move(w));
}

}  // namespace

void ParkedBytes::Park(uint32_t buffer, CacheBlob bytes) {
    SetContents(buffer, sizeof(uint32_t), nullptr);
    ++g_totals.parked, g_totals.bytes += bytes.Size();
    blob_ = std::make_unique<CacheBlob>(std::move(bytes));
}

void ParkedBytes::CallBack(uint32_t buffer) {
    SetContents(buffer, blob_->Size(), blob_->Data());
    --g_totals.parked, g_totals.bytes -= blob_->Size(), ++g_totals.cameBack;
    blob_.reset();
    cameBack_ = true;
}

bool BufferParking::Enabled() {
    static const bool on = [] {
        const char* e = std::getenv("SE_PARK_BUFFERS");
        return !(e && e[0] == '0');
    }();
    return on;
}

void BufferParking::Add(const std::shared_ptr<VertexBuffer>& buffer) {
    auto bytes = std::make_shared<const std::vector<uint8_t>>(buffer->TakeCpuCopy());
    if (Enabled() && bytes->size() >= kSmallest) Wait({buffer, {}, bytes, bytes->data(), bytes->size()});
}

void BufferParking::Add(const std::shared_ptr<IndexBuffer>& buffer) {
    auto indices = std::make_shared<const std::vector<uint32_t>>(buffer->TakeCpuCopy());
    if (Enabled() && indices->size() * sizeof(uint32_t) >= kSmallest) Wait({{}, buffer, indices, indices->data(), indices->size() * sizeof(uint32_t)});
}

BufferParking::Totals BufferParking::Now() { return g_totals; }

void BufferParking::Update(ThreadPool& pool, bool all) {
    std::vector<Waiting> added;
    {
        std::lock_guard<std::mutex> g(g_lock);
        added.swap(g_waiting);
    }
    for (Waiting& w : added) {
        auto shared = std::make_shared<Waiting>(std::move(w));
        leaving_.push_back({shared->vertices, shared->indices, pool.Submit([shared] { return ToDisk(*shared); })});
    }
    std::erase_if(leaving_, [all](Leaving& one) {
        if (!all && one.bytes.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        CacheBlob bytes = one.bytes.get();
        if (!bytes) return true;
        if (const auto vertices = one.vertices.lock()) vertices->Park(std::move(bytes));
        else if (const auto indices = one.indices.lock()) indices->Park(std::move(bytes));
        return true;
    });
}

}  // namespace se
