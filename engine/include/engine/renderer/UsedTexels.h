#pragma once
/**
 * UsedTexels - which texels of a picture a mesh shows, and mip levels made of those alone.
 *
 * Leaves cut out of a sheet as geometry leave most of the sheet unused. In the usual mip levels its
 * background (black, often) mixes into the leaves: far off they turn dark, though nothing about
 * their light changed.
 */
#include <array>
#include <cstdint>
#include <glm.hpp>
#include <map>
#include <vector>

namespace se {

class UsedTexels {
   public:
    // A triangle's texture coordinates, as the shader reads the picture (it repeats), and its size
    // on the mesh (m2).
    void Add(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, float area);
    bool Empty() const {
        return areas_.empty();
    }
    // The same for the same triangles in the same order.
    uint64_t Key() const {
        return key_;
    }
    // For a picture of w x h texels: how much of the mesh (m2) each one is seen on, 0 where no
    // triangle holds its middle. (One so small that it holds no middle uses those it touches.)
    std::vector<float> Weights(int w, int h) const;
    // The last level whose texels are no larger than the triangles: in a coarser one a needle takes
    // on the colour of the twig beside it in the picture, which the crown may hide.
    int LastLevel(int w, int h) const;

   private:
    std::map<std::array<float, 6>, float>
             areas_;  // (a leaf copied all over a crown reads the same texels each time)
    uint64_t key_ = 0xCBF29CE484222325ull;
};

// A picture (w x h, RGBA, moved in as level 0) and its mip levels down to 1 x 1, each texel the
// mean of the used texels under it, by how much of the mesh they cover: far off, where one texel
// stands for the whole sheet, it is the crown's colour. What no triangle uses takes the colour of
// the level above it. `light`: the picture is a colour, averaged as the light it stands for (x^2.2,
// as the shaders read it), not as the number stored.
std::vector<std::vector<uint8_t>> UsedMipLevels(std::vector<uint8_t> rgba, int w, int h,
                                                const UsedTexels& used, bool light);

}  // namespace se
