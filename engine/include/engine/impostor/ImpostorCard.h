#pragma once
/**
 * ImpostorCard - A finished atlas made ready to be drawn in the tree's place: its two pictures with their smaller levels, the
 * card cut in strips, and the material the engine draws it with (se::TextureMaterial::kShadingOctahedral).
 */
#include <memory>

#include "engine/impostor/PlantBake.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se::impostor {

class ImpostorCard {
   public:
    ImpostorCard() = default;
    ~ImpostorCard();
    ImpostorCard(const ImpostorCard&)            = delete;
    ImpostorCard& operator=(const ImpostorCard&) = delete;

    void Make(const Plant& tree, const ViewGrid& grid, PlantBake bake, const StripOptions& o);
    // The same pictures on another card.
    void Cut(const StripOptions& o);

    // The pictures' copy in memory, which Cut reads, given back.
    void DropPixels() { pixels_ = {}; }

    bool                                        Ready() const { return look_ != nullptr; }
    const std::shared_ptr<se::VertexArray>&     Mesh() const { return mesh_; }
    const std::shared_ptr<se::TextureMaterial>& Look() const { return look_; }
    float                                       Area() const { return area_; }  // of the whole square
    int                                         Triangles() const { return triangles_; }

   private:
    void Use(const StripTable& table, const StripOptions& o);
    void MakeMesh(int strips);

    std::shared_ptr<se::VertexArray>     mesh_;
    std::shared_ptr<se::TextureMaterial> look_;
    AtlasPixels                          pixels_;
    ViewGrid                             grid_{2, Dome::Upper};
    glm::vec3                            center_{0.0f};
    float                                radius_ = 0.0f, area_ = 1.0f;
    int                                  triangles_ = 0;
    uint32_t                             strips_ = 0;  // the table's texture
};

}  // namespace se::impostor
