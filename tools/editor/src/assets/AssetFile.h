#pragma once
/**
 * AssetFile.h - what a file of the project is and holds: its kind, a picture or a shape to show it
 * by, and a few facts about it.
 */
#include <imgui.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "Shape.h"
#include "ui/Widgets.h"

namespace mst {

struct AssetLook {
    ui::Icon    icon;
    ImVec4      color;
    const char* kind;
};
AssetLook LookOf(const std::filesystem::path& path, bool folder);

// Whether ReadAsset may find something to show in place of the icon.
bool HasPreview(const std::filesystem::path& path);

struct AssetFact {
    std::string name, value;
};

struct AssetFile {
    std::string                  kind;  // when the name of the file does not tell: "Animation"
    std::vector<AssetFact>       facts;
    Pixels                       picture;         // an image, or the wave of a sound
    std::shared_ptr<const Shape> shape;           // a model, an animation, or a material on a ball
    std::string                  text;            // the first part of a text file
    float                        seconds = 0.0f;  // of a sound
};

// From any thread. An image comes shrunk to `longest`.
AssetFile ReadAsset(const std::filesystem::path& path, int longest);

// The clip that shows best what the file is, and when: a file with one animation is that
// animation, one with several is a model.
ShapeView StillOf(const Shape& shape);

std::string SizeOfFile(uintmax_t bytes);  // "1.4 MB"

}  // namespace mst
