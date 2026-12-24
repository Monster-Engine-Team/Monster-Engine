#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/resources/ModelData.h"

namespace se {

class AnimationClip;

// What a file animates: its clips, and every node with its place at rest, a parent before its
// children. That is enough to show a file that has no mesh.
struct AnimatedNodes {
    std::vector<std::unique_ptr<AnimationClip>> clips;
    std::vector<BoneInfo>                       nodes;
    bool                                        hasMesh = false;
};

// Loads animations from FBX/GLTF files using Assimp
class AnimationLoader {
public:
    // Load the first animation from a file
    static std::unique_ptr<AnimationClip> Load(const std::string& path);
    
    // Load all animations from a file
    static std::vector<std::unique_ptr<AnimationClip>> LoadAll(const std::string& path);
    
    // Load animations embedded in a model file
    static std::vector<std::unique_ptr<AnimationClip>> LoadFromModel(const std::string& modelPath);

    // False when the file cannot be read; `out.clips` is empty when it animates nothing.
    static bool LoadNodes(const std::string& path, AnimatedNodes& out);
};

}  // namespace se
