#include "engine/renderer/LodModel.h"

#include <algorithm>
#include <cmath>

#include "engine/core/LoadProfile.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/Impostor.h"
#include "engine/renderer/MeshLod.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

constexpr size_t kFloats = 8;  // position, normal, texture coordinate

BufferLayout Layout() { return BufferLayout({{ShaderDataType::Float3, "a_Position"}, {ShaderDataType::Float3, "a_Normal"}, {ShaderDataType::Float2, "a_TexCoord"}}); }

void Bounds(const std::vector<float>& v, glm::vec3& lo, glm::vec3& hi) {
    lo = glm::vec3(1e30f), hi = glm::vec3(-1e30f);
    for (size_t i = 0; i + 2 < v.size(); i += kFloats) {
        const glm::vec3 p(v[i], v[i + 1], v[i + 2]);
        lo = glm::min(lo, p), hi = glm::max(hi, p);
    }
}

std::shared_ptr<VertexArray> Mesh(const std::shared_ptr<VertexBuffer>& vb, std::vector<uint32_t>& indices, const glm::vec3& lo, const glm::vec3& hi) {
    SE_LOAD_SCOPE("LodModel: gpu buffers");
    auto ib = std::make_shared<IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size()));
    auto va = std::make_shared<VertexArray>();
    va->AddVertexBuffer(vb);
    va->SetIndexBuffer(ib);
    va->SetLocalBounds(lo, hi);
    return va;
}

std::shared_ptr<VertexBuffer> Vertices(std::vector<float>& v) {
    SE_LOAD_SCOPE("LodModel: gpu buffers");
    auto vb = std::make_shared<VertexBuffer>(v.data(), static_cast<uint32_t>(v.size() * sizeof(float)));
    vb->SetLayout(Layout());
    return vb;
}

// A coarser level is drawn only if the finest is refused: its buffers, but the one it shares with that.
void ParkLevel(const VertexArray& level, const std::shared_ptr<VertexBuffer>& finest) {
    for (const auto& buffer : level.GetVertexBuffers())
        if (buffer != finest) BufferParking::Add(buffer);
    BufferParking::Add(level.GetIndexBuffer());
}

}  // namespace

std::shared_ptr<LodModel> LodModel::Build(std::vector<LodPartDesc> parts, const LodModelOptions& options) {
    SE_LOAD_SCOPE("LodModel::Build");
    std::shared_ptr<LodModel> m(new LodModel());
    m->options_ = options;
    bool any    = false;
    for (LodPartDesc& d : parts) {
        const size_t vertexCount = d.vertices.size() / kFloats;
        if (vertexCount < 3 || d.indices.size() < 3) continue;
        glm::vec3 lo, hi;
        Bounds(d.vertices, lo, hi);
        m->min_ = any ? glm::min(m->min_, lo) : lo;
        m->max_ = any ? glm::max(m->max_, hi) : hi;
        any     = true;
        Part part;
        part.name = d.name, part.look = d.look, part.pieces = d.pieces, part.shadows = d.shadows;
        const size_t triangles = d.indices.size() / 3;
        if (d.pieces) {
            // The finest level: all of it, or as many pieces as the budget allows.
            float first = 1.0f;
            if (options.maxPieceTriangles > 0 && triangles > options.maxPieceTriangles)
                first = static_cast<float>(options.maxPieceTriangles) / static_cast<float>(triangles);
            std::vector<float> keeps;
            if (first < 1.0f) keeps.push_back(first);
            for (float k : options.keeps) keeps.push_back(first * k);
            if (first >= 1.0f) {
                Level l;
                l.mesh      = Mesh(Vertices(d.vertices), d.indices, lo, hi);
                l.triangles = static_cast<uint32_t>(triangles);
                part.levels.push_back(l);
            }
            for (MeshThinLevel& t : MeshLod::Thin(d.vertices.data(), vertexCount, kFloats * sizeof(float), d.indices.data(), d.indices.size(), keeps, d.growth)) {
                if (!part.levels.empty() && t.Indices.size() * 10 > static_cast<size_t>(part.levels.back().triangles) * 3 * 9) continue;  // (not much smaller)
                const float grown = std::min(1.0f / std::sqrt(std::max(t.Keep, 1e-6f)), d.growth);
                if (t.Keep * grown * grown < d.minCover) break;  // (too sparse: this and every coarser one)
                std::vector<float> v(t.Vertices.size() * kFloats);
                for (size_t i = 0; i < t.Vertices.size(); ++i) {
                    const float* src = &d.vertices[static_cast<size_t>(t.Vertices[i]) * kFloats];
                    float*       dst = &v[i * kFloats];
                    std::copy(src, src + kFloats, dst);
                    dst[0] = t.Positions[i * 3], dst[1] = t.Positions[i * 3 + 1], dst[2] = t.Positions[i * 3 + 2];
                }
                glm::vec3 tlo, thi;
                Bounds(v, tlo, thi);
                Level l;
                l.mesh      = Mesh(Vertices(v), t.Indices, tlo, thi);
                l.error     = part.levels.empty() ? t.Error : std::max(t.Error, part.levels.back().error);
                l.triangles = static_cast<uint32_t>(t.Indices.size() / 3);
                part.levels.push_back(l);
            }
        } else {
            MeshLodOptions o;
            o.Ratios       = options.ratios;
            o.MaxError     = options.maxError;
            o.Normals      = d.vertices.data() + 3;
            o.NormalStride = kFloats * sizeof(float);
            std::vector<MeshLodLevel> levels = MeshLod::Build(d.vertices.data(), vertexCount, kFloats * sizeof(float), d.indices.data(), d.indices.size(), o);
            auto  vb = Vertices(d.vertices);
            Level l;
            l.mesh      = Mesh(vb, d.indices, lo, hi);
            l.triangles = static_cast<uint32_t>(triangles);
            part.levels.push_back(l);
            for (MeshLodLevel& s : levels) {
                Level c;
                c.mesh      = Mesh(vb, s.Indices, lo, hi);
                c.error     = s.Error;
                c.triangles = static_cast<uint32_t>(s.Indices.size() / 3);
                part.levels.push_back(c);
            }
        }
        // Its coarser levels are never made cluster geometry (AutoClusters): the finest is.
        for (size_t k = 1; k < part.levels.size(); ++k) {
            part.levels[k].mesh->Cluster().state = VertexArray::ClusterSlot::kRefused;
            ParkLevel(*part.levels[k].mesh, part.levels[0].mesh->GetVertexBuffers()[0]);
        }
        if (!part.levels.empty()) m->parts_.push_back(std::move(part));
    }
    return m->parts_.empty() ? nullptr : m;
}

float LodModel::From(const Part& part, int i, float fovY, float viewportHeight) const {
    if (i <= 0 || i >= static_cast<int>(part.levels.size())) return 0.0f;
    const float px = part.pieces ? options_.piecePixels : options_.pixels;
    float       d  = 0.0f;
    for (int k = 1; k <= i; ++k) d = std::max(d, MeshLod::Distance(part.levels[static_cast<size_t>(k)].error, fovY, viewportHeight, px));
    return d * (1.0f + options_.fadeBand);
}

LodModel::Pick LodModel::Choose(const Part& part, float distance, float scale, float fovY, float viewportHeight) const {
    Pick        p;
    const float px    = part.pieces ? options_.piecePixels : options_.pixels;
    const float d     = distance / std::max(scale, 1e-4f);  // (the levels' errors are at scale 1)
    float       start = 0.0f;
    for (int i = 1; i < static_cast<int>(part.levels.size()); ++i) {
        start = std::max(start, MeshLod::Distance(part.levels[static_cast<size_t>(i)].error, fovY, viewportHeight, px));
        if (d < start) break;
        const float end = start * (1.0f + options_.fadeBand);
        if (d < end) {
            p.level = i - 1, p.next = i, p.share = (d - start) / std::max(end - start, 1e-4f);
            return p;
        }
        p.level = i;
    }
    return p;
}

void LodModel::Submit(SceneRenderer& r, const std::shared_ptr<Material>& material, const glm::mat4& transform, bool shadows) const {
    const glm::mat4& proj   = r.GetProjection();
    const float      fovY   = 2.0f * std::atan(1.0f / std::max(proj[1][1], 1e-4f));
    const float      height = static_cast<float>(std::max(r.GetScreenHeight(), 1));
    const float      scale  = std::max({glm::length(glm::vec3(transform[0])), glm::length(glm::vec3(transform[1])), glm::length(glm::vec3(transform[2]))});
    const glm::vec3  centre = glm::vec3(transform * glm::vec4(Centre(), 1.0f));
    // From the eye to the model's near side (halfway in from its bounding sphere).
    const float distance = std::max(glm::length(centre - r.GetCameraPosition()) - 0.5f * Radius() * scale, 0.1f);
    for (const Part& part : parts_) {
        const bool cast = shadows && part.shadows;
        // Cluster geometry (or still to be): the finest level, its detail chosen cluster by cluster.
        if (AutoClusters::Wanted(*part.levels[0].mesh)) {
            r.Submit(part.levels[0].mesh, material, transform, cast, true, 1.0f, part.look);
            continue;
        }
        const Pick   p = Choose(part, distance, scale, fovY, height);
        const Level& a = part.levels[static_cast<size_t>(p.level)];
        if (p.next < 0 || p.share <= 1e-3f) {
            r.Submit(a.mesh, material, transform, cast, true, 1.0f, part.look);
            continue;
        }
        const Level& b = part.levels[static_cast<size_t>(p.next)];
        r.SubmitFaded(a.mesh, material, transform, part.look, -p.share, cast);
        r.SubmitFaded(b.mesh, material, transform, part.look, p.share, cast);
    }
}

void LodModel::SetImpostor(std::shared_ptr<Impostor> impostor, float pixels, float depth) {
    impostor_       = std::move(impostor);
    impostorPixels_ = std::max(pixels, 0.1f);
    impostorDepth_  = std::max(depth, 0.0f);
}

float LodModel::ImpostorFrom(float fovY, float viewportHeight) const {
    if (!impostor_) return 0.0f;
    return std::max(MeshLod::Distance(impostor_->Texel(), fovY, viewportHeight, impostorPixels_), impostorDepth_ * impostor_->HalfWidth());
}

void LodBatch::Begin(const SceneRenderer& r, float dt) {
    const glm::mat4& proj = r.GetProjection();
    fovY_                 = 2.0f * std::atan(1.0f / std::max(proj[1][1], 1e-4f));
    height_               = static_cast<float>(std::max(r.GetScreenHeight(), 1));
    eye_                  = r.GetCameraPosition();
    triangles_            = 0;
    shadowTriangles_      = 0;
    impostors_            = 0;
    handing_              = 0;
    dt_                   = std::max(dt, 0.0f);
    ++frame_;
    // Copies not added for a while are forgotten (seen again, they start whole).
    if (frame_ % 120 == 0)
        for (auto it = held_.begin(); it != held_.end();) it = it->second.frame + 2 < frame_ ? held_.erase(it) : std::next(it);
}

void LodBatch::Add(const LodModel& model, const glm::mat4& transform, bool shadows, uint32_t id) {
    const float     scale    = std::max({glm::length(glm::vec3(transform[0])), glm::length(glm::vec3(transform[1])), glm::length(glm::vec3(transform[2]))});
    const glm::vec3 centre   = glm::vec3(transform * glm::vec4(model.Centre(), 1.0f));
    const float     distance = std::max(glm::length(centre - eye_) - 0.5f * model.Radius() * scale, 0.1f);  // (as LodModel::Submit)
    const auto&     parts    = model.Parts();
    const Impostor* imp      = model.GetImpostor();
    const float     from     = imp ? model.ImpostorFrom(fovY_, height_) * scale : 0.0f;
    const float     band     = from * model.Options().fadeBand;
    Held&           h        = held_[id];
    const bool      fresh    = h.model != &model || h.frame + 1 != frame_;  // (not added last frame: nothing to hand over from)
    const float     step     = handOver_ > 0.0f ? dt_ / handOver_ : 1.0f;
    h.model = &model, h.frame = frame_;
    // Its impostor: past the band, and not nearer than its distance; in the band, as it was.
    if (!imp) h.impostor = false;
    else if (distance >= from + band) h.impostor = true;
    else if (distance < from) h.impostor = false;
    else if (fresh) h.impostor = distance >= from + 0.5f * band;
    if (fresh) h.imp = h.impostor ? 1.0f : 0.0f;
    else h.imp = h.impostor ? std::min(h.imp + step, 1.0f) : std::max(h.imp - step, 0.0f);
    if (fresh || h.level.size() != parts.size()) h.level.assign(parts.size(), -1), h.from.assign(parts.size(), -1), h.t.assign(parts.size(), 1.0f);
    bool handing = h.imp > 0.0f && h.imp < 1.0f;
    // Far enough for its impostor's card to cast its shadow (SetShadowCardFrom): its parts cast none.
    const bool card = imp && shadows && shadowCardFrom_ > 0.0f && distance >= shadowCardFrom_;
    if (card) shadows = false;
    for (size_t i = 0; i < parts.size(); ++i) {
        const LodModel::Part& part = parts[i];
        // The level its distance wants; in a band between two, the one of them it has.
        const LodModel::Pick p    = model.Choose(part, distance, scale, fovY_, height_);
        int                  want = p.level;
        if (p.next >= 0 && p.share > 1e-3f) want = h.level[i] == p.level || h.level[i] == p.next ? h.level[i] : (p.share < 0.5f ? p.level : p.next);
        if (h.level[i] < 0) h.level[i] = static_cast<int8_t>(want), h.from[i] = -1, h.t[i] = 1.0f;
        else if (want != h.level[i]) {
            if (h.from[i] == want) std::swap(h.level[i], h.from[i]), h.t[i] = 1.0f - h.t[i];  // (back to where it came from)
            else h.from[i] = h.level[i], h.level[i] = static_cast<int8_t>(want), h.t[i] = 0.0f;
        }
        if (h.from[i] >= 0 && (h.t[i] = std::min(h.t[i] + step, 1.0f)) >= 1.0f) h.from[i] = -1;
        if (h.imp >= 1.0f) continue;  // gone into its impostor
        const LodModel::Level& a    = part.levels[static_cast<size_t>(h.level[i])];
        const bool             cast = shadows && part.shadows;
        // Its shadow cast by a coarser level (SetShadowLod), whole.
        int shadow = h.level[i];
        if (cast && shadowLod_ > 1.0f) shadow = std::max(shadow, model.Choose(part, distance * shadowLod_, scale, fovY_, height_).level);
        const LodModel::Level& s = part.levels[static_cast<size_t>(shadow)];
        if (h.imp > 0.0f || h.from[i] < 0) {
            // Whole (under its impostor's hand-over: over what the impostor leaves of the pixels).
            const float fade     = h.imp > 0.0f ? -h.imp : 0.0f;
            const bool  together = cast && shadow == h.level[i];
            Put(a.mesh, part.look, a.triangles, transform, fade, together, true);
            if (cast && !together) Put(s.mesh, part.look, s.triangles, transform, fade, true, false);
            continue;
        }
        const LodModel::Level& b = part.levels[static_cast<size_t>(h.from[i])];
        Put(b.mesh, part.look, b.triangles, transform, -h.t[i], false, true);
        Put(a.mesh, part.look, a.triangles, transform, h.t[i], false, true);
        if (cast) Put(s.mesh, part.look, s.triangles, transform, 0.0f, true, false);
        handing = true;
    }
    if (handing) ++handing_;
    if (h.imp <= 0.0f && !card) return;
    // The impostor (as in Add without an id), and the card casting the shadow under its hand-over.
    int   va = 0, vb = 0;
    float t  = 0.0f;
    imp->Choose(transform, eye_, va, vb, t);
    glm::mat4 m = transform;
    m[1][3]     = static_cast<float>(va);
    m[2][3]     = t < 0.01f ? 0.0f : std::min(t, 1.0f);
    const bool whole = h.imp >= 1.0f;
    if (h.imp > 0.0f) ++impostors_, Put(imp->Card(), imp->Look(), 2, m, whole ? 0.0f : h.imp, card ? whole : shadows);
    if (card && !whole) Put(imp->Card(), imp->Look(), 2, m, 0.0f, true, false);
}

void LodBatch::Put(const std::shared_ptr<VertexArray>& mesh, const std::shared_ptr<TextureMaterial>& look, uint32_t triangles, const glm::mat4& transform,
                   float fade, bool cast, bool seen) {
    if (fade <= -1.0f || (!seen && !cast)) return;
    Batch& b = batches_by_[{mesh.get(), cast, fade != 0.0f, seen}];
    if (!b.mesh) b.mesh = mesh, b.look = look;
    b.transforms.push_back(transform);
    b.fades.push_back(fade);
    if (seen) triangles_ += triangles;
    if (cast) shadowTriangles_ += triangles;
}

void LodBatch::Add(const LodModel& model, const glm::mat4& transform, bool shadows) {
    const float     scale    = std::max({glm::length(glm::vec3(transform[0])), glm::length(glm::vec3(transform[1])), glm::length(glm::vec3(transform[2]))});
    const glm::vec3 centre   = glm::vec3(transform * glm::vec4(model.Centre(), 1.0f));
    const float     distance = std::max(glm::length(centre - eye_) - 0.5f * model.Radius() * scale, 0.1f);  // (as LodModel::Submit)
    // Its impostor's share: none nearer than its distance, all of it past the hand-over band.
    const Impostor* imp   = model.GetImpostor();
    const float     from  = imp ? model.ImpostorFrom(fovY_, height_) * scale : 0.0f;
    const float     band  = from * model.Options().fadeBand;
    const float     share = imp && distance > from ? std::min((distance - from) / std::max(band, 1e-4f), 1.0f) : 0.0f;
    // Far enough for its impostor's card to cast its shadow (SetShadowCardFrom): its parts cast none.
    const bool card = imp && shadows && shadowCardFrom_ > 0.0f && distance >= shadowCardFrom_;
    if (card) shadows = false;
    // A pick put as it is: its level whole, or handing over to the next (dithered, each over its
    // share); `over`: the impostor's share it leaves, the level whole under it.
    auto put = [&](const LodModel::Part& part, const LodModel::Pick& p, float over, bool cast, bool seen) {
        const LodModel::Level& a = part.levels[static_cast<size_t>(p.level)];
        if (over > 0.0f) {
            Put(a.mesh, part.look, a.triangles, transform, -over, cast, seen);
            return;
        }
        if (p.next < 0 || p.share <= 1e-3f) {
            Put(a.mesh, part.look, a.triangles, transform, 0.0f, cast, seen);
            return;
        }
        const LodModel::Level& b = part.levels[static_cast<size_t>(p.next)];
        Put(a.mesh, part.look, a.triangles, transform, -p.share, cast, seen);
        Put(b.mesh, part.look, b.triangles, transform, p.share, cast, seen);
    };
    auto same = [](const LodModel::Pick& a, const LodModel::Pick& b) {
        const bool wholeA = a.next < 0 || a.share <= 1e-3f, wholeB = b.next < 0 || b.share <= 1e-3f;
        if (a.level != b.level || wholeA != wholeB) return false;
        return wholeA || (a.next == b.next && std::abs(a.share - b.share) <= 1e-3f);
    };
    for (const LodModel::Part& part : model.Parts()) {
        // Handing over to the impostor: the part as its level is (whole), over what the impostor
        // leaves of the pixels (and of the shadow map's: the impostor's card casts the rest,
        // turned to the sun). Gone into it: nothing.
        if (share >= 1.0f) continue;
        LodModel::Pick p    = model.Choose(part, distance, scale, fovY_, height_);
        const bool     cast = shadows && part.shadows;
        LodModel::Pick s    = p;
        if (cast && shadowLod_ > 1.0f) s = model.Choose(part, distance * shadowLod_, scale, fovY_, height_);
        if (share > 0.0f) p.next = s.next = -1, p.share = s.share = 0.0f;  // (whole under the impostor)
        if (!cast || same(p, s)) {
            put(part, p, share, cast, true);
            continue;
        }
        put(part, p, share, false, true);  // seen, casting nothing
        put(part, s, share, true, false);  // casting, not seen
    }
    if (share <= 0.0f && !card) return;
    // The impostor: the picture nearest before the way it is seen, and the next one's share,
    // blended by the shader (model.vert: the picture's number in the transform's [1][3], the
    // share in [2][3]), over the impostor's share of the pixels.
    int   va = 0, vb = 0;
    float t  = 0.0f;
    imp->Choose(transform, eye_, va, vb, t);
    glm::mat4 m = transform;
    m[1][3]     = static_cast<float>(va);
    m[2][3]     = t < 0.01f ? 0.0f : std::min(t, 1.0f);
    // (Its shadow: the card turned to the sun, the picture from the sun's side, the shader's.)
    const bool whole = share >= 1.0f;
    if (share > 0.0f) ++impostors_, Put(imp->Card(), imp->Look(), 2, m, whole ? 0.0f : share, card ? whole : shadows);
    if (card && !whole) Put(imp->Card(), imp->Look(), 2, m, 0.0f, true, false);
}

void LodBatch::Submit(SceneRenderer& r, const std::shared_ptr<Material>& material) {
    batches_ = 0;
    for (auto& [key, b] : batches_by_) {
        if (b.transforms.empty()) continue;
        r.SubmitBatch(b.mesh, material, b.look, b.transforms.data(), b.fades.data(), b.transforms.size(), std::get<1>(key), std::get<3>(key));
        b.transforms.clear(), b.fades.clear();
        ++batches_;
    }
}

uint32_t LodModel::Triangles(int level) const {
    uint32_t n = 0;
    for (const Part& p : parts_) n += p.levels[static_cast<size_t>(std::clamp(level, 0, static_cast<int>(p.levels.size()) - 1))].triangles;
    return n;
}

}  // namespace se
