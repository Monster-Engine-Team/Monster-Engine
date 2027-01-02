#include "engine/ui/native/render/UIRetainedMesh.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <type_traits>

#include "engine/ui/native/render/UIBackdrop.h"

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
        if (corners[i].y > 0.5f) continue;
        glm::vec2 at{x.x * pixel.x + x.y * pixel.y + x.z, y.x * pixel.x + y.y * pixel.y + y.z};
        if (const glm::vec4& depth = depths[i]; depth.w > 0.5f)
            at /= depth.x * pixel.x + depth.y * pixel.y + depth.z;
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
    field(8, 1, offsetof(UIVertex, tilt));
    const auto packed = [](GLuint place, GLint size, GLenum type, GLboolean whole, size_t offset) {
        glEnableVertexAttribArray(place);
        glVertexAttribPointer(place, size, type, whole, sizeof(UIVertex),
                              reinterpret_cast<void*>(offset));
    };
    packed(5, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(UIVertex, color2));
    packed(6, 2, GL_HALF_FLOAT, GL_FALSE, offsetof(UIVertex, blend));
    packed(7, 2, GL_SHORT, GL_TRUE, offsetof(UIVertex, arc));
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
        if (last && texture != UIGeometry::kBackdrop && last->texture != UIGeometry::kBackdrop &&
            last->scissor == quads_.scissors[i] && Same(last->cuts, quads_.cuts[i]) &&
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

glm::vec4 UIRetainedMesh::Bounds(uint32_t quad) const {
    const UIVertex* corners = quads_.vertices.data() + size_t(quad) * kVertices;
    glm::vec2       low = corners[0].position, high = low;
    for (uint32_t i = 1; i < kVertices; ++i)
        low = glm::min(low, corners[i].position), high = glm::max(high, corners[i].position);
    if (const glm::ivec4& cut = quads_.scissors[quad]; cut.z >= 0) {
        low  = glm::max(low, glm::vec2(cut));
        high = glm::min(high, glm::vec2(cut.x + cut.z, cut.y + cut.w));
    }
    return {low, high};
}

// The one of this batch, and those after it with the same blur, until one is over something that
// was drawn since, or so far from the others that more would be blurred for nothing than for them.
UIRetainedMesh::Behind UIRetainedMesh::Gather(size_t batch) const {
    const auto area = [](const glm::vec4& of) {
        return std::max(of.z - of.x, 0.0f) * std::max(of.w - of.y, 0.0f);
    };
    const uint32_t first = batches_[batch].first;
    Behind         behind{Bounds(first), quads_.vertices[size_t(first) * kVertices].box.z, first};
    float          used = area(behind.region);
    std::vector<glm::vec4> drawn;
    uint32_t               next = first;
    for (size_t k = batch + 1; k < batches_.size(); ++k) {
        if (batches_[k].texture != UIGeometry::kBackdrop) continue;
        const uint32_t  quad = batches_[k].first;
        const glm::vec4 at   = Bounds(quad);
        for (; next < quad; ++next)
            if (quads_.textures[next] != UIGeometry::kNothing) drawn.push_back(Bounds(next));
        const bool      over = std::any_of(drawn.begin(), drawn.end(), [&](const glm::vec4& o) {
            return o.x < at.z && at.x < o.z && o.y < at.w && at.y < o.w;
        });
        const glm::vec4 both{
            glm::min(glm::vec2(behind.region), glm::vec2(at)),
            glm::max(glm::vec2(behind.region.z, behind.region.w), glm::vec2(at.z, at.w))};
        used += area(at);
        if (over || quads_.vertices[size_t(quad) * kVertices].box.z != behind.sigma ||
            area(both) > 2.0f * used)
            break;
        behind.region = both, behind.last = quad;
    }
    return behind;
}

void UIRetainedMesh::Draw(const glm::vec2& viewport, uint32_t program, UIBackdrop& backdrop) {
    if (batchesChanged_) MakeBatches();
    if (batches_.empty()) return;
    Send();
    UICutsPtr cuts;  // (the canvas starts with none)
    Behind    behind;
    uint32_t  blurred = 0;
    glm::vec2 blurredScale{0.0f};
    for (size_t i = 0; i < batches_.size(); ++i) {
        const Batch& batch   = batches_[i];
        uint32_t     texture = batch.texture;
        if (texture == UIGeometry::kBackdrop) {
            if (blurred == 0 || batch.first > behind.last) {
                behind  = Gather(i);
                blurred = backdrop.Blur(behind.region, behind.sigma, viewport, blurredScale);
                glUseProgram(program);
                glBindVertexArray(vao_);
                glEnable(GL_BLEND);
            }
            if (blurred == 0) continue;
            texture = blurred;
            glUniform3f(glGetUniformLocation(program, "uBehind"), blurredScale.x, blurredScale.y,
                        std::ceil(viewport.y));
        }
        if (!Same(cuts, batch.cuts)) {
            cuts = batch.cuts;
            glUniform1i(glGetUniformLocation(program, "uCutCount"), cuts ? cuts->count : 0);
            glUniform1i(glGetUniformLocation(program, "uMaskAt"),
                        cuts && cuts->mask ? cuts->maskAt : -1);
            if (cuts) {
                glUniform4fv(glGetUniformLocation(program, "uCutRows"), UICuts::kMost * 2,
                             &cuts->rows[0].x);
                glUniform4fv(glGetUniformLocation(program, "uCutCorners"), UICuts::kMost,
                             &cuts->corners[0].x);
                glUniform4fv(glGetUniformLocation(program, "uCutDepths"), UICuts::kMost,
                             &cuts->depths[0].x);
                glUniform4fv(glGetUniformLocation(program, "uCutFades"), UICuts::kMost,
                             &cuts->fades[0].x);
                if (cuts->mask) {
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, cuts->mask);
                    glActiveTexture(GL_TEXTURE0);
                }
            }
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        const glm::ivec4& cut = batch.scissor;
        if (cut.z < 0) {
            glDisable(GL_SCISSOR_TEST);
        } else {
            glEnable(GL_SCISSOR_TEST);
            glScissor(cut.x,
                      static_cast<int>(viewport.y - static_cast<float>(cut.y) -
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
