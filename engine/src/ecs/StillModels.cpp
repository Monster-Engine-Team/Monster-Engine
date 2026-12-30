#include "engine/ecs/StillModels.h"

#include <algorithm>
#include <cstdlib>

#include "engine/renderer/Material.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/resources/Model.h"

namespace se {

bool StillModels::On() {
    static const bool on = [] {
        const char* v = std::getenv("SE_STILL_BLOCKS");
        return !v || v[0] != '0';
    }();
    return on;
}

void StillModels::Begin(size_t models) {
    blocks_.resize((models + kBlock - 1) / kBlock);
    partsOf_.clear();
    kept_ = 0;
}

uint64_t StillModels::Parts(const Model& model) {
    const auto [it, isNew] = partsOf_.try_emplace(&model, 1469598103934665603ull);
    if (!isNew) return it->second;
    auto add = [&](const void* p) { it->second = (it->second ^ reinterpret_cast<uintptr_t>(p)) * 1099511628211ull; };
    add(model.GetSubMeshes().data());
    for (const SubMesh& s : model.GetSubMeshes()) {
        add(s.GetVertexArray().get()), add(s.GetMaterial().get()), add(s.GetMaterialInstance()), add(s.GetTextureMaterial().get());
        if (s.GetMaterial()) add(s.GetMaterial()->GetShader().get());
    }
    return it->second;
}

void StillModels::Look(size_t b, const std::array<Seen, kBlock>& now) {
    Block& block = blocks_[b];
    if (now == block.was) ++block.same;
    else block.was = now, block.same = 0, block.kept = false;
}

bool StillModels::Place(size_t b, SceneRenderer& renderer, LastLooks& looks) {
    Block& block = blocks_[b];
    if (!On() || !block.kept) return false;
    block.kept = std::ranges::all_of(block.models, [&](const auto& m) { return Parts(*m.first) == m.second; }) && renderer.SubmitStill(block.parts);
    if (!block.kept) {
        block.same = 0;
        return false;
    }
    for (const auto& [shader, submesh] : block.looks) {
        const auto l = std::ranges::find_if(looks, [&](const auto& x) { return x.first == shader; });
        if (l != looks.end()) l->second = submesh;
        else looks.emplace_back(shader, submesh);
    }
    ++kept_;
    return true;
}

void StillModels::BeginSubmit(size_t b, SceneRenderer& renderer) {
    if (!On()) return;
    Block& block  = blocks_[b];
    block.keeping = block.same >= kSettled && (block.same - kSettled) % kAgain == 0 && std::ranges::none_of(block.was, [](const Seen& s) { return s.posed; });
    if (block.keeping) renderer.BeginStill(block.parts);
}

void StillModels::EndSubmit(size_t b, SceneRenderer& renderer, const std::vector<std::shared_ptr<Model>>& owners, const LastLooks& looks) {
    if (!On() || !blocks_[b].keeping) return;
    Block& block  = blocks_[b];
    block.keeping = false;
    block.kept    = renderer.EndStill();
    block.models.clear(), block.looks.clear();
    if (!block.kept) {
        block.parts = {};
        return;
    }
    for (const auto& m : owners)
        if (std::ranges::none_of(block.models, [&](const auto& had) { return had.first == m; })) block.models.emplace_back(m, Parts(*m));
    for (const auto& l : looks)
        if (std::ranges::any_of(block.models, [&](const auto& m) { return l.second >= m.first->GetSubMeshes().data() && l.second < m.first->GetSubMeshes().data() + m.first->GetSubMeshes().size(); })) block.looks.push_back(l);
}

}  // namespace se
