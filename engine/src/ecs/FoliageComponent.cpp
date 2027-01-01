#include "engine/ecs/FoliageComponent.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <gtx/quaternion.hpp>
#include <vector>

#include "engine/Log.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/perf/FrameLog.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/Frustum.h"
#include "engine/renderer/GroundCover.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/Model.h"
#include "engine/resources/ModelManager.h"

namespace se {

/** @brief Keeps compact local placements, expanding only nearby cells into a bounded transform
 * cache. */
class FoliageCells {
    // FOL1, little endian count, eight floats per copy: position, Euler degrees, scale and range
    // rank.
    using Point = std::array<float, 8>;
    struct Cell {
        size_t    begin, end;
        glm::vec3 center;
        float     radius;
        int       slot = -1;
    };
    struct Candidate {
        size_t index;
        float  distance;
    };
    static constexpr int   kPage = 32;
    std::vector<Point>     points_;
    std::vector<Cell>      cells_;
    std::vector<Candidate> active_;
    std::vector<glm::mat4> cache_, visible_, shadows_;
    std::vector<float>     fades_, shadowFades_;
    std::vector<int>       free_;
    std::shared_ptr<Model> model_;
    std::vector<std::shared_ptr<TextureMaterial>> looks_;
    float                  radius_ = 0.f;
    struct Transition {
        std::vector<glm::mat4> transforms;
        std::vector<float>     weights;
    };
    std::vector<Transition> bands_;

    // While the model still owns the source buffers, prepare conventional levels for
    // the fade band and for hardware or materials without cluster support.
    static void PrepareLevels(const std::shared_ptr<VertexArray>& va) {
        if (!va->Lods().empty() || va->GetVertexBuffers().size() != 1 || !va->GetIndexBuffer())
            return;
        const auto& vb      = va->GetVertexBuffers().front();
        const auto* bytes   = vb ? vb->CpuCopy() : nullptr;
        const auto* indices = va->GetIndexBuffer()->CpuCopy();
        if (!bytes || !indices || indices->size() / 3 < AutoLodOptions().MinTriangles) return;
        const auto& layout = vb->GetLayout();
        const auto& fields = layout.GetElements();
        const auto  stride = layout.GetStride();
        if (fields.size() < 2 || fields[0].Type != ShaderDataType::Float3 ||
            fields[1].Type != ShaderDataType::Float3 || stride < 24 || stride % 4 != 0 ||
            bytes->size() % stride != 0 || fields[0].Offset != 0 || fields[1].Offset != 12)
            return;
        const auto count = bytes->size() / stride;
        if (std::any_of(indices->begin(), indices->end(),
                        [count](uint32_t index) { return index >= count; }))
            return;
        const auto* vertices = reinterpret_cast<const float*>(bytes->data());
        AutoLod::Attach(va, vertices, count, stride, indices->data(), indices->size(), vertices + 3,
                        stride);
    }

    static glm::vec3 At(const Point& p) {
        return {p[0], p[1], p[2]};
    }
    static glm::mat4 Expand(const Point& p) {
        auto m = glm::mat4_cast(glm::quat(glm::radians(glm::vec3(p[3], p[4], p[5]))));
        m[0] *= p[6];
        m[1] *= p[6];
        m[2] *= p[6];
        m[3] = glm::vec4(At(p), 1.f);
        return m;
    }

   public:
    bool Load(const FoliageComponent& spec) {
        std::ifstream f(spec.Placements, std::ios::binary | std::ios::ate);
        const auto    bytes = f.tellg();
        uint32_t      header[2]{};
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x314c4f46 ||
            header[1] > 4000000 || bytes != std::streamoff(8 + sizeof(Point) * header[1]))
            return false;
        points_.resize(header[1]);
        if (points_.empty()) return true;
        if (!f.read(reinterpret_cast<char*>(points_.data()),
                    std::streamsize(sizeof(Point) * points_.size())))
            return false;
        for (const auto& p : points_) {
            for (float v : p)
                if (!std::isfinite(v) || std::abs(v) > 1e7f) return false;
            if (p[6] <= 0.f || p[6] > 1e4f || p[7] < 0.f || p[7] > 1.f) return false;
        }
        const auto key = [](const Point& p) {
            return std::pair{std::floor(p[0] / 6.f), std::floor(p[2] / 6.f)};
        };
        // Consecutive pages of a dense cell can be rejected on their lowest rank.
        std::stable_sort(points_.begin(), points_.end(), [&](const auto& a, const auto& b) {
            const auto ka = key(a), kb = key(b);
            return spec.FullDensity > 0.f && ka == kb ? a[7] < b[7] : ka < kb;
        });
        for (size_t i = 0; i < points_.size();) {
            const auto first = i;
            auto       lo = At(points_[i]), hi = lo;
            while (i < points_.size() && i - first < kPage &&
                   key(points_[first]) == key(points_[i])) {
                const auto p = At(points_[i++]);
                lo           = glm::min(lo, p);
                hi           = glm::max(hi, p);
            }
            cells_.push_back({first, i, (lo + hi) * .5f, glm::length(hi - lo) * .5f});
        }
        const int pages =
            std::min(int(cells_.size()), std::clamp(spec.ResidentCopies, 0, 4000000) / kPage);
        cache_.resize(size_t(pages) * kPage);
        for (int i = 0; i < pages; ++i) free_.push_back(i * kPage);
        active_.reserve(cells_.size());
        model_ = ModelManager::Load(spec.File);
        if (!model_) return false;
        for (const auto& part : model_->GetSubMeshes()) {
            auto look = part.GetTextureMaterial();
            // Wind meshes encode bend and shade in their UVs. Keep the shared model unchanged.
            if (spec.Wind && look && !look->Albedo && !look->Shading) {
                look = std::make_shared<TextureMaterial>(*look);
                look->Shading = TextureMaterial::kShadingFoliage;
                look->TwoSided = true;
                for (auto& colour : look->ShadingParams)
                    colour = glm::vec4(glm::vec3(look->BaseColor), look->RoughnessFactor);
            }
            looks_.push_back(std::move(look));
            const auto& va = part.GetVertexArray();
            if (!va) continue;
            PrepareLevels(va);
            if (bands_.size() <= va->Lods().size()) bands_.resize(va->Lods().size() + 1);
            if (!va->HasLocalBounds())
                radius_ = 1e6f;
            else
                radius_ = std::max(radius_, glm::length(glm::max(glm::abs(va->LocalBoundsMin()),
                                                                 glm::abs(va->LocalBoundsMax()))));
        }
        return true;
    }

    void Draw(const FoliageComponent& spec, const glm::mat4& world, const Frustum& view,
              SceneRenderer& renderer, const std::shared_ptr<Material>& fallback) {
        if (!model_ || !(spec.Reach > 0)) return;
        const glm::vec3 eye = renderer.GetCameraPosition();
        const float     scale =
            std::max({glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])),
                      glm::length(glm::vec3(world[2]))});
        const float spread = std::clamp(spec.Spread, 0.f, 500.f),
                    fade   = std::clamp(spec.Fade, .1f, 100.f);
        const float limit  = spec.Reach + spread + fade;
        const bool  thin = spec.FullDensity > 0.f;
        const float growth = thin ? std::clamp(spec.Growth, 1.f, 2.f) : 1.f;
        active_.clear();
        visible_.clear();
        fades_.clear();
        shadows_.clear();
        shadowFades_.clear();
        for (size_t i = 0; i < cells_.size(); ++i) {
            auto&           cell  = cells_[i];
            const glm::vec3 delta = glm::vec3(world * glm::vec4(cell.center, 1.f)) - eye;
            const float d = (thin ? glm::length(delta) : std::sqrt(delta.x * delta.x + delta.z * delta.z)) -
                            scale * cell.radius;
            if (d <= limit && (!thin || d <= spec.FullDensity ||
                               points_[cell.begin][7] * .75f < GroundCover::Density(d, spec.FullDensity, limit)))
                active_.push_back({i, d});
            else if (cell.slot >= 0 && d > limit + 2.f) {
                free_.push_back(cell.slot);
                cell.slot = -1;
            }
        }
        const auto less = [](const Candidate& a, const Candidate& b) {
            return a.distance < b.distance;
        };
        const bool cast = spec.ShadowReach > 0 && spec.ShadowCopies > 0;
        if (cast || active_.size() > cache_.size() / kPage)
            std::sort(active_.begin(), active_.end(), less);
        size_t expanded = 0;
        for (const auto& candidate : active_) {
            auto& cell = cells_[candidate.index];
            if (cell.slot < 0 && !free_.empty()) {
                cell.slot = free_.back();
                free_.pop_back();
                for (size_t i = cell.begin; i < cell.end; ++i)
                    cache_[cell.slot + i - cell.begin] = Expand(points_[i]);
            }
            for (size_t i = cell.begin; i < cell.end; ++i) {
                const auto& p      = points_[i];
                const auto  center = glm::vec3(world * glm::vec4(At(p), 1));
                const float x = center.x - eye.x, z = center.z - eye.z;
                const float end = spec.Reach + p[7] * spread + fade;
                const float y   = thin ? center.y - eye.y : 0.f;
                const float d2  = x * x + z * z + y * y;
                if (d2 >= end * end) continue;
                const float d    = std::sqrt(d2);
                float factor = 1.f;
                if (thin && d > spec.FullDensity) {
                    const float kept = GroundCover::Density(d, spec.FullDensity, limit);
                    const float rank = std::max(p[7], .0001f);
                    if (kept <= .75f * rank) continue;
                    const float sink = glm::smoothstep(.75f * rank, rank, kept);
                    factor = std::min(growth, d / spec.FullDensity) * sink;
                    if (factor < .001f) continue;
                }
                const bool draw = view.IsSphereInside(center, radius_ * scale * p[6] * factor + .25f);
                const bool  shadow =
                    cast && d < spec.ShadowReach && shadows_.size() < size_t(spec.ShadowCopies);
                if (!draw && !shadow) continue;
                // A cache miss must never remove cover or introduce a hard ring at the budget.
                auto m = world * (cell.slot >= 0 ? cache_[cell.slot + i - cell.begin] : Expand(p));
                if (thin) {
                    m[0] *= factor;
                    m[1] *= std::min(factor, 1.f);
                    m[2] *= factor;
                }
                expanded += cell.slot < 0;
                const float share = glm::smoothstep(0.f, fade, end - d);
                if (draw && share > 0.f) {
                    visible_.push_back(m);
                    fades_.push_back(share);
                }
                if (shadow) {
                    const float s =
                        std::min(share, glm::smoothstep(0.f, std::min(fade, spec.ShadowReach),
                                                        spec.ShadowReach - d));
                    if (s > 0.f) {
                        shadows_.push_back(m);
                        shadowFades_.push_back(s);
                    }
                }
            }
        }
        size_t partIndex = 0;
        for (const auto& part : model_->GetSubMeshes()) {
            const auto& look = looks_[partIndex++];
            const auto& material = part.GetMaterial() ? part.GetMaterial() : fallback;
            if (!material) continue;
            const auto& va   = part.GetVertexArray();
            if (!va) continue;
            if (thin && va->Lods().empty() && !AutoClusters::Wanted(*va)) {
                renderer.SubmitBatch(va, material, look, visible_.data(), fades_.data(),
                                     visible_.size(), false, true);
                renderer.SubmitBatch(va, material, look, shadows_.data(), shadowFades_.data(),
                                     shadows_.size(), true, false);
                continue;
            }
            const float fov =
                2.f * std::atan(1.f / std::max(.0001f, std::abs(renderer.GetProjection()[1][1])));
            const float height = float(std::max(1, renderer.GetScreenHeight()));
            const auto  submit = [&](const auto& copies, const auto& weights, bool shadowOnly) {
                if (copies.empty()) return;
                for (auto& batch : bands_) {
                    batch.transforms.clear();
                    batch.weights.clear();
                }
                for (size_t i = 0; i < copies.size(); ++i) {
                    const auto& m = copies[i];
                    // SubmitBatch bypasses cluster selection. A fading copy must not move
                    // every whole copy of its species into the full-resolution cutout pass.
                    if (!shadowOnly && weights[i] >= 1.f && AutoClusters::Wanted(*va)) {
                        renderer.Submit(va, material, m, false, true, 1.f, look);
                        continue;
                    }
                    int         level    = -1;
                    float       size     = 1.f;
                    const float distance = AutoLod::Distance(*va, m, eye, &size);
                    const auto& mesh     = AutoLod::Pick(va, distance, size, fov, height, &level);
                    if (!shadowOnly && weights[i] >= 1.f) {
                        renderer.Submit(mesh, material, m, false, true, 1.f, look);
                        continue;
                    }
                    auto& batch = bands_[size_t(level)];
                    batch.transforms.push_back(m);
                    batch.weights.push_back(weights[i]);
                }
                for (size_t l = 0; l <= va->Lods().size(); ++l) {
                    auto& batch = bands_[l];
                    if (!batch.transforms.empty())
                        renderer.SubmitBatch(l == 0 ? va : va->Lods()[l - 1], material, look,
                                             batch.transforms.data(), batch.weights.data(),
                                             batch.transforms.size(), shadowOnly, !shadowOnly);
                }
            };
            submit(visible_, fades_, false);
            submit(shadows_, shadowFades_, true);
        }
        auto& log = perf::FrameLog::Get();
        log.Count("foliage: visible", double(visible_.size()));
        log.Count("foliage: shadows", double(shadows_.size()));
        log.Count("foliage: uncached", double(expanded));
        log.Count("foliage: resident slots", double(cache_.size() - free_.size() * kPage));
    }
};

void FoliageComponent::Reload() {
    Cells.reset();
    if (File.empty() || Placements.empty()) return;
    auto cells = std::make_shared<FoliageCells>();
    if (cells->Load(*this))
        Cells = std::move(cells);
    else
        SE_LOG_ERROR("Cannot load foliage placements '{}' for '{}'", Placements, File);
}

void FoliageComponent::Submit(Scene& scene, SceneRenderer& renderer,
                              const std::shared_ptr<Material>& fallback) {
    auto layers = scene.GetAllEntitiesWith<FoliageComponent, TransformComponent>();
    if (layers.begin() == layers.end()) return;
    SE_PROFILE_SCOPE_COLOR("RenderSystem::Foliage", ProfilerColors::SunFlower);
    Frustum view;
    view.ExtractPlanes(renderer.GetViewProjection());
    for (auto id : layers) {
        auto& spec = layers.get<FoliageComponent>(id);
        if (spec.Enabled && spec.Cells)
            spec.Cells->Draw(spec, layers.get<TransformComponent>(id).WorldMatrix, view, renderer,
                             fallback);
    }
}
}  // namespace se
