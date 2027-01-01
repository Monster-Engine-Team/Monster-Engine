#include "engine/impostor/Plant.h"

#include "engine/renderer/Buffer.h"
#include "engine/resources/Model.h"

namespace se::impostor {

Plant Plant::Of(const Model& model) {
    Plant     plant;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const SubMesh& part : model.GetSubMeshes()) {
        const auto& mesh = part.GetVertexArray();
        if (!mesh || !mesh->GetIndexBuffer() || !mesh->HasLocalBounds() || !part.GetTextureMaterial()) continue;
        plant.parts.push_back({mesh, part.GetTextureMaterial()});
        plant.triangles += mesh->GetIndexBuffer()->GetCount() / 3;
        lo = glm::min(lo, mesh->LocalBoundsMin()), hi = glm::max(hi, mesh->LocalBoundsMax());
    }
    if (plant.parts.empty()) return plant;
    plant.center = 0.5f * (lo + hi);
    plant.radius = 0.5f * glm::length(hi - lo);
    return plant;
}

}  // namespace se::impostor
