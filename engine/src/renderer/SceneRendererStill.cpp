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

// What the maps of the blocks placed this frame are wanted in: of the parts of a look, the nearest ones alone are gone
// through copy by copy, until none left can be nearer.
void SceneRenderer::FinishStill() {
    struct Ask {
        const TextureMaterial* look;
        float                  least;
        const StillParts::Part* part;
    };
    if (textureWants_.On()) {
        static thread_local std::vector<Ask> asks;
        asks.clear();
        for (const StillParts::Part* p : stillAsks_)
            if (p->look.Texture && p->look.Texture->HasAnyTexture()) asks.push_back({p->look.Texture.get(), textureWants_.Least(*p->mesh, p->sphere, p->scale), p});
        std::ranges::sort(asks, [](const Ask& a, const Ask& b) { return a.look != b.look ? a.look < b.look : a.least < b.least; });
        for (size_t i = 0; i < asks.size();) {
            const TextureMaterial* look   = asks[i].look;
            float                  wanted = std::numeric_limits<float>::max();
            for (; i < asks.size() && asks[i].look == look; ++i)
                if (asks[i].least < wanted) wanted = std::min(wanted, textureWants_.Wanted(*asks[i].part->mesh, asks[i].part->worlds.data(), asks[i].part->worlds.size()));
            TextureWants::AskAll(*look, wanted);
        }
    }
    stillAsks_.clear();
}

bool SceneRenderer::SubmitStill(const StillParts& still) {
    if (!still.whole || !AutoClusters::Enabled() || still.generation != Clusters().Generation() || still.wind != Wind::Speed() || still.tracked != TracksMovers()) return false;
    for (const StillParts::Part& p : still.parts) {
        const VertexArray::ClusterSlot& slot = p.mesh->Cluster();
        if (slot.state != VertexArray::ClusterSlot::kReady || slot.mesh != p.number || !AutoClustering().LookFits(p.look)) return false;
    }
    Clusters().PlaceAgain(still.placed);
    for (const StillParts::Part& p : still.parts) {
        stillAsks_.push_back(&p);
        AutoClustering().CountPlaced(p.worlds.size());
        if (p.places.empty()) continue;
        VertexArray::PlacesKept& kept = p.mesh->Places();
        kept.Turn(placeFrame_);
        kept.now.insert(kept.now.end(), p.places.begin(), p.places.end());
    }
    return true;
}

}  // namespace se
