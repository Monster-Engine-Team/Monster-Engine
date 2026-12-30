// SceneRendererStill.cpp - Models that stand still, placed again as they were (StillParts.h).
#include <algorithm>

#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/StillParts.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/Wind.h"

namespace se {

namespace {

// The ball round every copy of the part, and the largest one's scale.
void Bound(StillParts::Part& part) {
    const glm::vec3 lo = part.mesh->LocalBoundsMin(), hi = part.mesh->LocalBoundsMax(), mid = 0.5f * (lo + hi);
    glm::vec3       least(1e30f), most(-1e30f);
    part.scale = 1e-6f;
    for (const glm::mat4& w : part.worlds) {
        const glm::vec3 at(w * glm::vec4(mid, 1.0f));
        least = glm::min(least, at), most = glm::max(most, at);
        part.scale = std::max({part.scale, glm::length(glm::vec3(w[0])), glm::length(glm::vec3(w[1])), glm::length(glm::vec3(w[2]))});
    }
    part.sphere = glm::vec4(0.5f * (least + most), 0.5f * glm::length(most - least) + 0.5f * glm::length(hi - lo) * part.scale);
}

}  // namespace

void SceneRenderer::BeginStill(StillParts& into) {
    into       = StillParts{};
    into.whole = AutoClusters::Enabled();
    stillInto_ = &into;
    if (into.whole) into.placed = Clusters().BeginPlaced();
}

void SceneRenderer::NoteStill(const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look, const Matrix4& world) {
    StillParts& to = *stillInto_;
    auto        it = std::ranges::find_if(to.parts, [&](const StillParts::Part& p) {
        return p.mesh == mesh && p.look.Texture == look.Texture && p.look.Shading == look.Shading && p.look.Emissive == look.Emissive && p.look.EmissiveFactor == look.EmissiveFactor;
    });
    if (it == to.parts.end()) it = to.parts.insert(it, {.mesh = mesh, .look = look, .number = mesh->Cluster().mesh});
    it->worlds.push_back(world);
    const VertexArray::PlacesKept& kept = mesh->Places();
    if (kept.frame != placeFrame_ || kept.now.empty() || kept.now.back().world != world) return;  // (too small to be told)
    it->places.push_back(kept.now.back());
    to.whole = to.whole && !kept.now.back().moves;
}

bool SceneRenderer::EndStill() {
    StillParts& to = *stillInto_;
    stillInto_     = nullptr;
    if (!to.whole) return false;
    Clusters().EndPlaced(to.placed);
    to.generation = Clusters().Generation();
    to.wind       = Wind::Speed();
    to.tracked    = TracksMovers();
    for (StillParts::Part& p : to.parts) Bound(p);
    return true;
}

// What the maps of a part are wanted in, asked for only where it is nearer than what was asked before it this frame.
void SceneRenderer::AskForStill(const StillParts::Part& part) {
    if (!textureWants_.On() || !part.look.Texture || !part.look.Texture->HasAnyTexture()) return;
    if (stillWantsFrame_ != placeFrame_) stillWants_.clear(), stillWantsFrame_ = placeFrame_;
    float& asked = stillWants_.try_emplace(part.look.Texture.get(), std::numeric_limits<float>::max()).first->second;
    if (textureWants_.Least(*part.mesh, part.sphere, part.scale) >= asked) return;
    const float wanted = textureWants_.Wanted(*part.mesh, part.worlds.data(), part.worlds.size());
    if (wanted >= asked) return;
    asked = wanted;
    TextureWants::AskAll(*part.look.Texture, wanted);
}

bool SceneRenderer::SubmitStill(const StillParts& still) {
    if (!still.whole || !AutoClusters::Enabled() || still.generation != Clusters().Generation() || still.wind != Wind::Speed() || still.tracked != TracksMovers()) return false;
    for (const StillParts::Part& p : still.parts) {
        const VertexArray::ClusterSlot& slot = p.mesh->Cluster();
        if (slot.state != VertexArray::ClusterSlot::kReady || slot.mesh != p.number || !AutoClustering().LookFits(p.look)) return false;
    }
    Clusters().PlaceAgain(still.placed);
    for (const StillParts::Part& p : still.parts) {
        AskForStill(p);
        AutoClustering().CountPlaced(p.worlds.size());
        if (p.places.empty()) continue;
        VertexArray::PlacesKept& kept = p.mesh->Places();
        kept.Turn(placeFrame_);
        kept.now.insert(kept.now.end(), p.places.begin(), p.places.end());
    }
    return true;
}

}  // namespace se
