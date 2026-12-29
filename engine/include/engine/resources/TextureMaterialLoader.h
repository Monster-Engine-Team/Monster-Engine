#pragma once

#include <filesystem>
#include <memory>

namespace se {

struct TextureMaterial;

// The material of a compiled .mstmat, for MeshRenderComponent::customTextureMaterial. Shared by all
// who ask for the same file while one of them keeps it. Null for an empty path or a file it cannot read.
std::shared_ptr<TextureMaterial> LoadTextureMaterial(const std::filesystem::path& path);

}  // namespace se
