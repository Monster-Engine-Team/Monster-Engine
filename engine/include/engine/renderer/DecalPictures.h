#pragma once

#include <cstdint>
#include <string>

namespace se {

// The pictures of the marks that have one (include/decals.glsl): a texture array, two layers a picture, its colour with
// what it covers and its normal. In blocks (BC7, kept in the BlockTextureCache) where the device reads them.
class DecalPictures {
   public:
    // From a sheet of `columns` x `rows` squares and one of their normals. False (and none held) if they cannot be read or
    // do not divide so.
    bool Load(const std::string& colour, const std::string& normal, int columns, int rows);
    void Release();

    uint32_t Array() const { return array_; }  // 0: none
    int      Count() const { return count_; }

   private:
    uint32_t array_ = 0;
    int      count_ = 0;
};

}  // namespace se
