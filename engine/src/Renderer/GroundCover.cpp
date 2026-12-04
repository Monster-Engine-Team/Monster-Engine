#include "engine/renderer/GroundCover.h"

#include <algorithm>
#include <cmath>

#include "engine/renderer/Frustum.h"
#include "engine/renderer/Impostor.h"
#include "engine/renderer/LodModel.h"
#include "engine/renderer/MeshLod.h"
#include "engine/renderer/SceneRenderer.h"

namespace se {

namespace {

// A copy's rank from its number: the same copies go first every run.
float Rank(uint32_t i) {
    uint32_t h = i * 747796405u + 2891336453u;
    h          = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h          = (h >> 22u) ^ h;
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

}  // namespace

int GroundCover::AddKind(std::shared_ptr<LodModel> model) {
    Kind k;
    k.model  = std::move(model);
    k.radius = k.model ? k.model->Radius() : 0.5f;
    if (k.model)
        for (const LodModel::Part& part : k.model->Parts()) {
            k.partBase.push_back(static_cast<uint32_t>(batches_.size()));
            k.partLevels.push_back(static_cast<int>(part.levels.size()));
            for (const LodModel::Level& level : part.levels)
                for (int faded = 0; faded < 2; ++faded)
                    for (int casts = 0; casts < 2; ++casts) {
                        Batch b;
                        b.mesh = level.mesh, b.look = part.look, b.triangles = level.triangles;
                        b.faded = faded != 0, b.casts = casts != 0;
                        batches_.push_back(std::move(b));
                    }
        }
    if (k.model && k.model->GetImpostor()) {
        const Impostor* imp = k.model->GetImpostor();
        k.impBase           = static_cast<uint32_t>(batches_.size());
        for (int faded = 0; faded < 2; ++faded)
            for (int casts = 0; casts < 2; ++casts) {
                Batch b;
                b.mesh = imp->Card(), b.look = imp->Look(), b.triangles = 2;
                b.faded = faded != 0, b.casts = casts != 0;
                batches_.push_back(std::move(b));
            }
    }
    kinds_.push_back(std::move(k));
    fovY_ = 0.0f;  // (the starts to be worked out again)
    return static_cast<int>(kinds_.size()) - 1;
}

void GroundCover::Add(int kind, const glm::vec3& at, float yaw, float scale) {
    if (kind < 0 || kind >= static_cast<int>(kinds_.size()) || !kinds_[static_cast<size_t>(kind)].model) return;
    Copy c;
    c.at = at, c.cs = std::cos(yaw), c.sn = std::sin(yaw), c.scale = scale, c.kind = kind;
    c.rank = Rank(static_cast<uint32_t>(copies_.size()));
    copies_.push_back(c);
}

void GroundCover::Clear() {
    copies_.clear(), cells_.clear();
    for (Batch& b : batches_) b.transforms.clear(), b.fades.clear();
}

void GroundCover::Build(const GroundCoverOptions& options) {
    options_ = options;
    cells_.clear();
    if (copies_.empty()) return;
    const float side = std::max(options_.cell, 0.5f);
    glm::vec2   lo(1e30f), hi(-1e30f);
    for (const Copy& c : copies_) lo = glm::min(lo, glm::vec2(c.at.x, c.at.z)), hi = glm::max(hi, glm::vec2(c.at.x, c.at.z));
    const int cols = std::max(1, static_cast<int>(std::ceil((hi.x - lo.x) / side + 1e-4f)));
    const int rows = std::max(1, static_cast<int>(std::ceil((hi.y - lo.y) / side + 1e-4f)));
    for (Copy& c : copies_) {
        const int i = std::clamp(static_cast<int>((c.at.x - lo.x) / side), 0, cols - 1);
        const int j = std::clamp(static_cast<int>((c.at.z - lo.y) / side), 0, rows - 1);
        c.cell      = static_cast<uint32_t>(j * cols + i);
    }
    // Cell by cell, each cell's copies by rank: a cell's first n are its n to keep.
    std::sort(copies_.begin(), copies_.end(), [](const Copy& a, const Copy& b) { return a.cell != b.cell ? a.cell < b.cell : a.rank < b.rank; });
    for (uint32_t i = 0; i < copies_.size();) {
        Cell     cell;
        uint32_t n = i;
        cell.first = i, cell.min = glm::vec3(1e30f), cell.max = glm::vec3(-1e30f);
        for (; n < copies_.size() && copies_[n].cell == copies_[i].cell; ++n) {
            const Copy& c = copies_[n];
            const float r = kinds_[static_cast<size_t>(c.kind)].radius * c.scale * std::max(options_.grow, 1.0f);
            cell.min = glm::min(cell.min, c.at - glm::vec3(r)), cell.max = glm::max(cell.max, c.at + glm::vec3(r));
        }
        cell.count = n - i;
        cells_.push_back(cell);
        i = n;
    }
}

float GroundCover::Kept(float distance) const {
    if (distance >= options_.reach) return 0.0f;
    const float full = std::max(options_.full, 0.01f);
    float       k    = distance <= full ? 1.0f : (full / distance) * (full / distance);
    const float from = 0.8f * options_.reach;
    if (distance > from) {
        const float t = (distance - from) / std::max(options_.reach - from, 1e-4f);
        k *= 1.0f - t * t * (3.0f - 2.0f * t);
    }
    return k;
}

void GroundCover::Starts(float fovY, float height) {
    fovY_ = fovY, height_ = height;
    for (Kind& k : kinds_) {
        k.starts.clear(), k.startBase.clear();
        if (!k.model) continue;
        k.impFrom = k.impBase != UINT32_MAX ? k.model->ImpostorFrom(fovY, height) : 0.0f;
        const LodModelOptions& o = k.model->Options();
        for (const LodModel::Part& part : k.model->Parts()) {
            k.startBase.push_back(static_cast<uint32_t>(k.starts.size()));
            const float px    = part.pieces ? o.piecePixels : o.pixels;
            float       start = 0.0f;
            k.starts.push_back(0.0f);
            for (size_t i = 1; i < part.levels.size(); ++i) {
                start = std::max(start, MeshLod::Distance(part.levels[i].error, fovY, height, px));
                k.starts.push_back(start);
            }
        }
    }
}

void GroundCover::Submit(SceneRenderer& r, const std::shared_ptr<Material>& material) {
    last_ = Stats{};
    if (copies_.empty() || cells_.empty()) return;
    const glm::mat4& proj   = r.GetProjection();
    const float      fovY   = 2.0f * std::atan(1.0f / std::max(proj[1][1], 1e-4f));
    const float      height = static_cast<float>(std::max(r.GetScreenHeight(), 1));
    if (fovY != fovY_ || height != height_) Starts(fovY, height);
    Frustum view;
    view.ExtractPlanes(r.GetViewProjection());
    const glm::vec3 eye = r.GetCameraPosition();
    for (const Cell& cell : cells_) {
        const float closest = glm::length(glm::clamp(eye, cell.min, cell.max) - eye);
        if (closest >= options_.reach || !view.IsBoxInside(cell.min, cell.max)) continue;
        ++last_.cellsSeen;
        const float most = Kept(closest);  // (no copy of the cell nearer than its nearest point)
        for (uint32_t i = cell.first; i < cell.first + cell.count; ++i) {
            const Copy& c = copies_[i];
            if (c.rank >= most) break;
            const float d = glm::length(c.at - eye);
            const float k = Kept(d);
            if (c.rank >= k) continue;
            // Going: sinking into the ground. Kept while others go: grown to cover for them.
            const float sink = std::min((k - c.rank) / (options_.fade * k + 1e-6f), 1.0f);
            const float grow = std::min(options_.grow, 1.0f / std::sqrt(std::max(k, 1e-4f)));
            const float s    = c.scale * grow * sink;
            if (s < 0.03f * c.scale) continue;
            glm::mat4 m(1.0f);
            m[0] = glm::vec4(c.cs * s, 0.0f, -c.sn * s, 0.0f);
            m[1] = glm::vec4(0.0f, s, 0.0f, 0.0f);
            m[2] = glm::vec4(c.sn * s, 0.0f, c.cs * s, 0.0f);
            m[3] = glm::vec4(c.at, 1.0f);
            const int   cast = d < options_.shadowReach ? 1 : 0;
            const Kind& kind = kinds_[static_cast<size_t>(c.kind)];
            const float band = kind.model->Options().fadeBand;
            const float ds   = d * options_.lodBias / std::max(s, 1e-4f);  // (the levels' distances are at scale 1)
            // Its impostor's share: none nearer than its distance, all of it past the hand-over band.
            // (By its own distance, not lodBias's: the picture is not the model, only as sharp.)
            const float di   = d / std::max(s, 1e-4f);
            const float over = kind.impFrom > 0.0f && di > kind.impFrom ? std::min((di - kind.impFrom) / std::max(kind.impFrom * band, 1e-4f), 1.0f) : 0.0f;
            for (size_t p = 0; p < kind.partBase.size() && over < 1.0f; ++p) {
                const float* st = &kind.starts[kind.startBase[p]];
                const int    L  = kind.partLevels[p];
                int          level = 0, next = -1;
                float        share = 0.0f;
                for (int l = 1; l < L; ++l) {
                    if (ds < st[l]) break;
                    const float end = st[l] * (1.0f + band);
                    if (ds < end) {
                        level = l - 1, next = l, share = (ds - st[l]) / std::max(end - st[l], 1e-4f);
                        break;
                    }
                    level = l;
                }
                const uint32_t base = kind.partBase[p];
                if (over > 0.0f) {  // (whole, over what the impostor leaves of the pixels)
                    Batch& b = batches_[base + static_cast<uint32_t>(level) * 4u + 2u + static_cast<uint32_t>(cast)];
                    b.transforms.push_back(m), b.fades.push_back(-over), last_.triangles += b.triangles;
                    continue;
                }
                if (next < 0 || share <= 1e-3f) {
                    Batch& b = batches_[base + static_cast<uint32_t>(level) * 4u + static_cast<uint32_t>(cast)];
                    b.transforms.push_back(m), last_.triangles += b.triangles;
                    continue;
                }
                Batch& a = batches_[base + static_cast<uint32_t>(level) * 4u + 2u + static_cast<uint32_t>(cast)];
                Batch& b = batches_[base + static_cast<uint32_t>(next) * 4u + 2u + static_cast<uint32_t>(cast)];
                a.transforms.push_back(m), a.fades.push_back(-share), last_.triangles += a.triangles;
                b.transforms.push_back(m), b.fades.push_back(share), last_.triangles += b.triangles;
            }
            if (over > 0.0f) {
                // The two pictures nearest the way it is seen, each over its share (handing over
                // from the model: the nearer alone). The picture's number in [1][3] (model.vert).
                int   va = 0, vb = 0;
                float t  = 0.0f;
                kind.model->GetImpostor()->Choose(m, eye, va, vb, t);
                auto put = [&](int view, float fade) {
                    Batch&    b = batches_[kind.impBase + (fade != 0.0f ? 2u : 0u) + static_cast<uint32_t>(cast)];
                    glm::mat4 v = m;
                    v[1][3]     = static_cast<float>(view);
                    b.transforms.push_back(v), b.fades.push_back(fade), last_.triangles += 2;
                };
                if (over < 1.0f) put(t < 0.5f ? va : vb, over);
                else if (t < 0.02f) put(va, 0.0f);
                else if (t > 0.98f) put(vb, 0.0f);
                else put(va, -t), put(vb, t);
                ++last_.impostors;
            }
            ++last_.drawn;
            last_.casting += static_cast<size_t>(cast);
        }
    }
    for (Batch& b : batches_) {
        if (b.transforms.empty()) continue;
        r.SubmitBatch(b.mesh, material, b.look, b.transforms.data(), b.faded ? b.fades.data() : nullptr, b.transforms.size(), b.casts, true);
        b.transforms.clear(), b.fades.clear();
        ++last_.batches;
    }
}

}  // namespace se
