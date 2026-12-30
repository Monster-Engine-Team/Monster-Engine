#pragma once
/**
 * StillMeshes - which of a frame's plain submissions stand still, for the voxels, and which move, as boxes for the rays.
 *
 * A copy is known by its mesh and its turn among that mesh's copies. One that has stood where it is for kStill frames
 * goes into the voxels (a weapon in a hand is drawn twice at one place between two steps of the game's clock: taken as
 * still for that, every level was filled again and again). How long is kept by the place, not only by the mesh: a tree
 * at the edge of two levels of detail does not fall out of the voxels as the eye sways.
 *
 * One as big as a door that moves is a box to the rays while it does and for kRest frames after; a thin one for as long
 * as there is room, for the voxels are thicker than it and close the gap it leaves.
 *
 * Begin, Add for every copy, End. The results hold until the next Begin. A frame like the one before allocates nothing.
 */
#include <cstdint>
#include <glm.hpp>
#include <unordered_map>
#include <vector>

#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

class StillMeshes {
public:
    static constexpr int kStill = 30, kRest = 300;  // frames

    struct Shape {
        const void*              Of = nullptr;  // what the mesh is known by from frame to frame
        VoxelLighting::PlainMesh Buffers;       // (its place and colours are each copy's)
        bool                     Bounded = false;
        glm::vec3                Lo{0.0f}, Hi{0.0f};
    };
    struct Look {
        glm::vec3 Albedo{0.5f}, Glow{0.0f};
    };

    // `movers`: those already found (SceneRenderer::TrackMover); taken over, and left empty.
    void Begin(const glm::vec3& eye, std::vector<VoxelLighting::Mover>& movers);
    void Add(const Shape& shape, const Look& look, const glm::mat4& world, const glm::vec4& sphere);
    void End();

    const std::vector<VoxelLighting::PlainMesh>& Meshes() const { return meshes_; }
    uint64_t                                     Signature() const { return signature_; }  // the same while what stands still is
    const std::vector<VoxelLighting::Mover>&     Movers() const { return movers_; }        // the nearest first, those at rest last
    // A box at rest that goes back to the voxels, others needing its place.
    bool Yields(const glm::mat4& box) const;

    static bool MoversOn();  // SE_GI_MOVERS=0: what moves is left out

private:
    // A number kept for each key in the last frame and in this one (-1: none), in one flat table.
    class PerFrame {
    public:
        struct Slot {
            uint64_t key   = 0;
            uint32_t frame = 0;  // 0: a free slot
            int16_t  last = -1, now = -1;
        };
        Slot& At(uint64_t key, uint32_t frame);  // (good until the next At)

    private:
        Slot& Find(uint64_t key);
        void  Grow(uint32_t frame);
        std::vector<Slot> slots_;
        size_t            used_ = 0;
    };
    struct Stood {
        glm::mat4 world;
        uint64_t  place;
        int       frames;
        bool      moves;  // it has moved since it came
    };
    struct Track {
        std::vector<Stood> was, now;  // by the copy's turn
        uint32_t           frame = 0;
    };
    Track& TrackOf(const void* mesh);
    bool   AsBox(const Shape& shape, const Look& look, const Stood* was, Stood& is, bool moved);

    std::unordered_map<const void*, Track>  tracks_;
    const void*                             trackedMesh_ = nullptr;
    Track*                                  tracked_     = nullptr;
    PerFrame                                places_, counted_;
    std::vector<VoxelLighting::PlainMesh>   meshes_;
    std::vector<VoxelLighting::Mover>       movers_;
    std::vector<glm::mat4>                  yields_;
    glm::vec3                               eye_{0.0f};
    uint64_t                                signature_ = 0;
    uint32_t                                frame_ = 0;
    size_t                                  placed_ = 0, placedLast_ = 0, meshesSeen_ = 0;
    bool                                    opened_ = false;  // a scene's second frame: what has not moved since the first stands
};

}  // namespace se::gi
