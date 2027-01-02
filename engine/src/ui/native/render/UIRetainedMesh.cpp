#include "engine/ui/native/render/UIRetainedMesh.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace se::ui {

namespace {

constexpr uint32_t kVertices = 4, kIndices = 6;  // of a rectangle

// Ranges closer than this are sent as one.
constexpr uint32_t kGap = 64;

static_assert(std::is_trivially_copyable_v<UIVertex>);

void Copy(const UIGeometry& from, uint32_t at, UIGeometry& to, uint32_t where, uint32_t count) {
    std::copy_n(from.vertices.begin() + at * kVertices, count * kVertices,
                to.vertices.begin() + where * kVertices);
    std::copy_n(from.textures.begin() + at, count, to.textures.begin() + where);
    std::copy_n(from.scissors.begin() + at, count, to.scissors.begin() + where);
    std::copy_n(from.cuts.begin() + at, count, to.cuts.begin() + where);
}

bool Same(const UICutsPtr& a, const UICutsPtr& b) {
    return a == b || (a && b && *a == *b);
}

}  // namespace

bool UICuts::Contains(const glm::vec2& pixel) const {
    for (size_t i = 0; i < size_t(count); ++i) {
        const glm::vec4 &x = rows[i * 2], &y = rows[i * 2 + 1];
        const glm::vec2  at{x.x * pixel.x + x.y * pixel.y + x.z,
                           y.x * pixel.x + y.y * pixel.y + y.z};
        const glm::vec2  q = glm::abs(at) - glm::vec2(x.w, y.w) + corners[i].x;
        if (glm::length(glm::max(q, 0.0f)) + std::min(std::max(q.x, q.y), 0.0f) > corners[i].x)
            return false;
    }
    return true;
}

void UIVertex::Describe() {
    const auto field = [](GLuint place, GLint size, size_t offset) {
        glEnableVertexAttribArray(place);
        glVertexAttribPointer(place, size, GL_FLOAT, GL_FALSE, sizeof(UIVertex),
                              reinterpret_cast<void*>(offset));
    };
    field(0, 2, offsetof(UIVertex, position));
    field(1, 2, offsetof(UIVertex, uv));
    field(2, 4, offsetof(UIVertex, color));
    field(3, 4, offsetof(UIVertex, shape));
    field(4, 4, offsetof(UIVertex, box));
}

void UIGeometry::Resize(uint32_t quads) {
    vertices.resize(size_t(quads) * kVertices, UIVertex{});
    textures.resize(quads, kNothing);
    scissors.resize(quads, glm::ivec4(0));
    cuts.resize(quads);
}

void UIRetainedMesh::Store(Part& part, const UIGeometry& drawn) {
    const uint32_t count = drawn.Quads();
    if (count > part.capacity) {
        // At the end for now: EndOrder puts it where it goes.
        part = {quads_.Quads(), count, count};
        quads_.Resize(part.first + count);
        Copy(drawn, 0, quads_, part.first, count);
        outOfOrder_ = true;
        return;
    }
    const uint32_t most = std::max(count, part.count);
    if (most == 0) return;
    const bool sameBatches =
        count == part.count &&
        std::equal(drawn.textures.begin(), drawn.textures.end(),
                   quads_.textures.begin() + part.first) &&
        std::equal(drawn.scissors.begin(), drawn.scissors.end(),
                   quads_.scissors.begin() + part.first) &&
        std::equal(drawn.cuts.begin(), drawn.cuts.end(), quads_.cuts.begin() + part.first, Same);
    if (sameBatches &&
        std::memcmp(drawn.vertices.data(), quads_.vertices.data() + size_t(part.first) * kVertices,
                    size_t(count) * kVertices * sizeof(UIVertex)) == 0)
        return;
    Copy(drawn, 0, quads_, part.first, count);
    for (uint32_t i = part.first + count; i < part.first + part.count; ++i) {
        std::fill_n(quads_.vertices.begin() + size_t(i) * kVertices, kVertices, UIVertex{});
        quads_.textures[i] = UIGeometry::kNothing;
    }
    part.count = count;
    changed_.push_back({part.first, part.first + most});
    batchesChanged_ |= !sameBatches;
}

void UIRetainedMesh::BeginOrder() {
    ordered_.Clear();
}

void UIRetainedMesh::Place(Part& part) {
    // Some room to grow: a number that gets one more digit stays where it is.
    const uint32_t wanted = part.count <= 1 ? part.count : (part.count + 3) / 4 * 4;
    Part           placed{ordered_.Quads(), part.count, std::max(wanted, part.capacity)};
    ordered_.Resize(placed.first + placed.capacity);
    Copy(quads_, part.first, ordered_, placed.first, part.count);
    part = placed;
}

void UIRetainedMesh::EndOrder() {
    std::swap(quads_, ordered_);
    changed_.assign(1, {0, quads_.Quads()});
    outOfOrder_ = false, batchesChanged_ = true;
}

void UIRetainedMesh::MakeBatches() {
    batches_.clear();
    for (uint32_t i = 0; i < quads_.Quads(); ++i) {
        const uint32_t texture = quads_.textures[i];
        if (texture == UIGeometry::kNothing) continue;
        Batch* last = batches_.empty() ? nullptr : &batches_.back();
        if (last && last->scissor == quads_.scissors[i] && Same(last->cuts, quads_.cuts[i]) &&
            (texture == UIGeometry::kAnyTexture || last->texture == UIGeometry::kAnyTexture ||
             last->texture == texture)) {
            if (texture != UIGeometry::kAnyTexture) last->texture = texture;
            last->count = i + 1 - last->first;
        } else {
            batches_.push_back({texture, quads_.scissors[i], quads_.cuts[i], i, 1});
        }
    }
    batchesChanged_ = false;
}

void UIRetainedMesh::Send() {
    const uint32_t quads = quads_.Quads();
    if (vao_ == 0) {
        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glGenBuffers(1, &ebo_);
        room_ = 0;
    }
    glBindVertexArray(vao_);
    if (quads > room_) {
        room_ = quads + quads / 2;
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(size_t(room_) * kVertices * sizeof(UIVertex)), nullptr,
                     GL_STATIC_DRAW);
        UIVertex::Describe();
        std::vector<uint32_t> indices;
        indices.reserve(size_t(room_) * kIndices);
        for (uint32_t i = 0; i < room_; ++i)
            for (uint32_t corner : {0u, 1u, 2u, 0u, 2u, 3u})
                indices.push_back(i * kVertices + corner);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(indices.size() * sizeof(uint32_t)), indices.data(),
                     GL_STATIC_DRAW);
        changed_.assign(1, {0, quads});
    }
    if (changed_.empty()) return;
    std::sort(changed_.begin(), changed_.end(),
              [](const Range& a, const Range& b) { return a.first < b.first; });
    size_t last = 0;
    for (size_t i = 1; i < changed_.size(); ++i) {
        if (changed_[i].first <= changed_[last].end + kGap)
            changed_[last].end = std::max(changed_[last].end, changed_[i].end);
        else
            changed_[++last] = changed_[i];
    }
    changed_.resize(last + 1);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    constexpr size_t kQuad = kVertices * sizeof(UIVertex);
    for (const Range& range : changed_)
        if (range.end > range.first)
            glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(range.first * kQuad),
                            static_cast<GLsizeiptr>((range.end - range.first) * kQuad),
                            quads_.vertices.data() + size_t(range.first) * kVertices);
    changed_.clear();
}

void UIRetainedMesh::Draw(float viewportHeight, uint32_t program) {
    if (batchesChanged_) MakeBatches();
    if (batches_.empty()) return;
    Send();
    UICutsPtr cuts;  // (the canvas starts with none)
    for (const Batch& batch : batches_) {
        if (!Same(cuts, batch.cuts)) {
            cuts = batch.cuts;
            glUniform1i(glGetUniformLocation(program, "uCutCount"), cuts ? cuts->count : 0);
            if (cuts) {
                glUniform4fv(glGetUniformLocation(program, "uCutRows"), UICuts::kMost * 2,
                             &cuts->rows[0].x);
                glUniform4fv(glGetUniformLocation(program, "uCutCorners"), UICuts::kMost,
                             &cuts->corners[0].x);
            }
        }
        glBindTexture(GL_TEXTURE_2D, batch.texture);
        const glm::ivec4& cut = batch.scissor;
        if (cut.z < 0) {
            glDisable(GL_SCISSOR_TEST);
        } else {
            glEnable(GL_SCISSOR_TEST);
            glScissor(cut.x,
                      static_cast<int>(viewportHeight - static_cast<float>(cut.y) -
                                       static_cast<float>(cut.w)),
                      cut.z, std::max(0, cut.w));
        }
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(batch.count * kIndices), GL_UNSIGNED_INT,
                       reinterpret_cast<void*>(size_t(batch.first) * kIndices * sizeof(uint32_t)));
    }
}

void UIRetainedMesh::Release() {
    if (vao_ == 0) return;
    glDeleteBuffers(1, &vbo_);
    glDeleteBuffers(1, &ebo_);
    glDeleteVertexArrays(1, &vao_);
    vao_ = vbo_ = ebo_ = 0;
}

}  // namespace se::ui
