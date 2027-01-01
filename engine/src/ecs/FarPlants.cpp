#include "engine/ecs/FarPlants.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "engine/Log.h"
#include "engine/ecs/RenderSystem.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/resources/Model.h"

namespace se {

namespace {
constexpr float kChange = 0.1f;  // of the distance: how long the impostor takes to come in
constexpr float kLeast  = 4.0f;  // radii: nearer, the eye sees round the card
}  // namespace

bool FarPlants::Add(const std::shared_ptr<Model>& model, const Options& o) {
    if (!model || plants_.contains(model.get())) return model != nullptr;
    const auto            start = std::chrono::steady_clock::now();
    const impostor::Plant plant = impostor::Plant::Of(*model);
    if (plant.parts.empty()) return false;
    for (const impostor::PlantPart& part : plant.parts) part.mesh->KeepLeaves();
    impostor::PlantBake bake  = impostor::BakePlant(plant, o.bake);
    const float         texel = bake.TexelSize();
    const char*         from  = bake.fromDisk ? "read" : "photographed";
    auto                kind  = std::make_unique<Kind>();
    kind->card.Make(plant, impostor::ViewGrid(o.bake.side, impostor::Dome::Upper), std::move(bake), o.bake.card);
    kind->card.DropPixels();
    kind->model = model, kind->center = plant.center, kind->radius = plant.radius, kind->texel = texel, kind->pixels = o.pixels, kind->traced = o.traced;
    plants_.emplace(model.get(), std::move(kind));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    SE_LOG_INFO("Far plants: '{}', {} triangles, {} views, {:.1f} cm a texel, {} in {} ms", model->GetName(), plant.triangles, o.bake.side * o.bake.side, 100.0f * texel, from,
                took);
    return true;
}

void FarPlants::Begin(SceneRenderer& renderer, const LodView& view, size_t blocks) {
    on_ = !plants_.empty() && renderer.CanDrawOctahedral();
    if (!on_) return;
    eye_ = view.Eye;
    standing_.resize(blocks);
    const float pixelsAway = 0.5f * view.Height / std::tan(0.5f * view.Fov);  // that a metre covers, a metre away
    for (auto& [model, kind] : plants_) {
        kind->from = std::max(kind->texel * pixelsAway / std::max(kind->pixels, 0.01f), kLeast * kind->radius);
        kind->card.Look()->ShadingParams[4].z = kind->traced * kind->from;
        kind->places.clear(), kind->shares.clear();
    }
}

bool FarPlants::Stand(size_t block, const Model* model, const glm::mat4& world) {
    if (!on_) return false;
    const auto found = plants_.find(model);
    if (found == plants_.end()) return false;
    Kind&       kind  = *found->second;
    const float from  = kind.from * glm::length(glm::vec3(world[1]));
    const float away  = glm::distance(eye_, glm::vec3(world * glm::vec4(kind.center, 1.0f)));
    const float share = (away - from) / (kChange * from);
    if (share <= 0.0f) return false;
    standing_[block].push_back({&kind, world, std::min(share, 1.0f)});
    return share >= 1.0f;
}

void FarPlants::Submit(SceneRenderer& renderer, const std::shared_ptr<Material>& material) {
    if (!on_ || !material) return;
    for (auto& block : standing_) {
        for (const Standing& s : block) s.kind->places.push_back(s.world), s.kind->shares.push_back(s.share);
        block.clear();
    }
    for (auto& [model, kind] : plants_)
        if (!kind->places.empty()) renderer.SubmitBatch(kind->card.Mesh(), material, kind->card.Look(), kind->places.data(), kind->shares.data(), kind->places.size());
}

}  // namespace se
