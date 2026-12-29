#include "engine/resources/TextureMaterialLoader.h"

#include <string>
#include <unordered_map>

#include "engine/assets/MaterialAssetLoader.h"
#include "engine/renderer/MaterialInstance.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

std::shared_ptr<TextureMaterial> LoadTextureMaterial(const std::filesystem::path& path) {
    if (path.empty()) return nullptr;
    // (Absolute: two projects opened one after the other can have the same relative path.)
    static std::unordered_map<std::string, std::weak_ptr<TextureMaterial>> loaded;
    std::error_code                                                        ec;
    auto& known = loaded[std::filesystem::absolute(path, ec).lexically_normal().string()];
    if (auto there = known.lock()) return there;

    const auto instance = MaterialAssetLoader::Load(path);
    if (!instance) return nullptr;

    auto material       = std::make_shared<TextureMaterial>();
    material->Albedo    = instance->GetTextureShared(TextureSlot::Albedo);
    material->Normal    = instance->GetTextureShared(TextureSlot::Normal);
    material->Metallic  = instance->GetTextureShared(TextureSlot::Metallic);
    material->Roughness = instance->GetTextureShared(TextureSlot::Roughness);
    material->AO        = instance->GetTextureShared(TextureSlot::AO);
    material->Emissive  = instance->GetTextureShared(TextureSlot::Emissive);

    const auto& def           = instance->GetDefinition();
    material->BaseColor       = def.baseColor;
    material->MetallicFactor  = def.metallic;
    material->RoughnessFactor = def.roughness;
    material->EmissiveColor   = def.emissiveColor;
    known                     = material;
    return material;
}

}  // namespace se
