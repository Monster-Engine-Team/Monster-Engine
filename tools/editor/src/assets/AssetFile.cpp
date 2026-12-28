#include "AssetFile.h"

#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>

#include "Platform.h"
#include "engine/animation/AnimationLoader.h"
#include "engine/animation/SkinnedModelLoader.h"
#include "engine/animation/graph/GraphAsset.h"
#include "engine/assets/MaterialAssetSerializer.h"
#include "engine/audio/Audio.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

std::string ExtensionOf(const fs::path& path) {
    std::string text = ToUtf8(path.extension());
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool OneOf(const std::string& extension, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* x) { return extension == x; });
}

std::vector<uint8_t> Bytes(const fs::path& path, size_t most = SIZE_MAX) {
    std::error_code ec;
    const auto      size = fs::file_size(path, ec);
    std::ifstream   in(path, std::ios::binary);
    if (ec || !in) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(std::min<uintmax_t>(size, most)));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(in.gcount()));
    return bytes;
}

template <class... Values>
std::string Text(const char* format, Values... values) {
    char text[128];
    std::snprintf(text, sizeof(text), format, values...);
    return text;
}

// 1234567 -> "1,234,567"
std::string Count(size_t number) {
    std::string text = std::to_string(number);
    for (int at = static_cast<int>(text.size()) - 3; at > 0; at -= 3)
        text.insert(static_cast<size_t>(at), ",");
    return text;
}

// ---- images

Pixels ReadImage(const fs::path& path, int longest, int* wide = nullptr, int* high = nullptr,
                 int* channels = nullptr) {
    const auto bytes = Bytes(path);
    int        w = 0, h = 0, n = 0;
    Pixels     out;
    if (bytes.empty() || bytes.size() > INT_MAX) return out;
    stbi_set_flip_vertically_on_load_thread(0);
    uint8_t* data =
        stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4);
    if (!data) return out;
    out.width = w, out.height = h;
    out.rgba.assign(data, data + static_cast<size_t>(w) * h * 4);
    stbi_image_free(data);
    if (wide) *wide = w, *high = h, *channels = n;
    return Shrunk(std::move(out), longest);
}

void Image(AssetFile& out, const fs::path& path, int longest) {
    int w = 0, h = 0, n = 0;
    out.picture = ReadImage(path, longest, &w, &h, &n);
    if (!out.picture) return;
    out.facts.push_back({"Size", Text("%d x %d", w, h)});
    const char* names[] = {"Gray", "Gray, alpha", "RGB", "RGB, alpha"};
    out.facts.push_back({"Channels", names[std::clamp(n, 1, 4) - 1]});
}

// ---- models

void Model(AssetFile& out, const fs::path& path) {
    const std::string file  = ToUtf8(path);
    auto              shape = std::make_shared<Shape>();
    bool              mesh  = true;
    if (!OneOf(ExtensionOf(path), {".obj"})) {
        se::AnimatedNodes nodes;
        if (!se::AnimationLoader::LoadNodes(file, nodes)) return;
        std::erase_if(nodes.clips, [](const auto& clip) { return !clip; });
        mesh = nodes.hasMesh;
        if (!mesh) shape->bones = std::move(nodes.nodes);
        shape->clips = std::move(nodes.clips);
    }
    if (mesh) {
        auto data = se::SkinnedModelLoader::Load(file);
        if (!data) return;
        size_t triangles = 0, vertices = 0;
        for (auto& part : data->SubMeshes) {
            triangles += part.Indices.size() / 3, vertices += part.Vertices.size();
            shape->parts.push_back(
                {std::move(part.Vertices), std::move(part.Indices), part.MaterialIndex});
        }
        std::map<std::string, std::shared_ptr<const Pixels>> maps;
        for (const auto& material : data->Materials) {
            Surface surface;
            surface.color = glm::vec3(material.DiffuseColor);
            if (!material.DiffuseTexturePath.empty()) {
                auto& map = maps[material.DiffuseTexturePath];
                if (!map)
                    map = std::make_shared<Pixels>(ReadImage(material.DiffuseTexturePath, 1024));
                if (*map) surface.colorMap = map;
            }
            shape->surfaces.push_back(std::move(surface));
        }
        out.facts.push_back({"Triangles", Count(triangles)});
        out.facts.push_back({"Vertices", Count(vertices)});
        out.facts.push_back({"Meshes", Count(shape->parts.size())});
        out.facts.push_back({"Materials", Count(data->Materials.size())});
        const glm::vec3 size = data->Bounds.Max - data->Bounds.Min;
        out.facts.push_back({"Size", Text("%.3g x %.3g x %.3g m", size.x, size.y, size.z)});
        shape->bones       = std::move(data->Bones);
        shape->rootInverse = data->GlobalInverseTransform;
    } else {
        if (shape->clips.empty()) return;
        out.kind = "Animation";
    }
    if (!shape->bones.empty() && mesh) out.facts.push_back({"Bones", Count(shape->bones.size())});
    if (shape->clips.size() == 1) {
        const auto& clip = *shape->clips[0];
        out.facts.push_back({"Animation", Text("%.2f s", clip.GetDurationInSeconds())});
        out.facts.push_back({"Moved bones", Count(clip.GetChannels().size())});
    } else if (!shape->clips.empty()) {
        out.facts.push_back({"Animations", Count(shape->clips.size())});
    }
    out.shape = shape;
}

// ---- materials

std::shared_ptr<const Pixels> Embedded(const std::optional<se::EmbeddedTextureData>& from) {
    if (!from || !from->IsValid()) return nullptr;
    const auto&  head  = from->header;
    const size_t count = static_cast<size_t>(head.width) * head.height;
    if (head.format > static_cast<uint8_t>(se::TextureCompressionFormat::Raw_R8) ||
        head.channels < 1 || head.channels > 4 || from->pixels.size() < count * head.channels)
        return nullptr;
    Pixels map;
    map.width = static_cast<int>(head.width), map.height = static_cast<int>(head.height);
    map.rgba.resize(count * 4);
    for (size_t i = 0; i < count; ++i) {
        // (Its first row is the bottom.)
        const size_t   row  = head.height - 1 - i / head.width;
        const uint8_t* p    = &from->pixels[(row * head.width + i % head.width) * head.channels];
        const bool     gray = head.channels < 3;
        map.rgba[i * 4] = p[0], map.rgba[i * 4 + 1] = gray ? p[0] : p[1];
        map.rgba[i * 4 + 2] = gray ? p[0] : p[2], map.rgba[i * 4 + 3] = 255;
    }
    return std::make_shared<Pixels>(Shrunk(std::move(map), 1024));
}

void Material(AssetFile& out, const fs::path& path) {
    std::ifstream     in(path, std::ios::binary);
    se::MaterialAsset asset;
    if (!in || !se::MaterialAssetSerializer().Deserialize(asset, in)) return;
    const auto& d = asset.definition;
    Surface     surface;
    surface.color        = glm::vec3(d.baseColor);
    surface.glow         = d.emissiveColor * d.emissiveFactor;
    surface.metallic     = d.metallic;
    surface.roughness    = d.roughness;
    surface.colorMap     = Embedded(asset.albedoTexture);
    surface.metallicMap  = Embedded(asset.metallicTexture);
    surface.roughnessMap = Embedded(asset.roughnessTexture);
    out.shape            = std::make_shared<Shape>(Ball(surface));
    int textures         = 0;
    for (const auto* one : {&asset.albedoTexture, &asset.normalTexture, &asset.metallicTexture,
                            &asset.roughnessTexture, &asset.aoTexture, &asset.emissiveTexture})
        textures += one->has_value();
    out.facts.push_back(
        {"Color", Text("%.2f, %.2f, %.2f", d.baseColor.r, d.baseColor.g, d.baseColor.b)});
    out.facts.push_back({"Metallic", Text("%.2f", d.metallic)});
    out.facts.push_back({"Roughness", Text("%.2f", d.roughness)});
    out.facts.push_back({"Textures", std::to_string(textures)});
}

// ---- sounds

void Sound(AssetFile& out, const fs::path& path) {
    const auto  bytes = Bytes(path);
    se::PcmData pcm;
    if (!se::DecodeSound(bytes.data(), bytes.size(), pcm) || pcm.Frames() == 0) return;
    out.seconds = pcm.Seconds();
    out.facts.push_back({"Length", Text("%.2f s", out.seconds)});
    out.facts.push_back({"Rate", Text("%d Hz", pcm.sampleRate)});
    out.facts.push_back({"Channels", pcm.channels == 1   ? "Mono"
                                     : pcm.channels == 2 ? "Stereo"
                                                         : std::to_string(pcm.channels)});
    // The loudest of each column, up and down.
    constexpr int kWide = 512, kHigh = 256;
    out.picture = {kWide, kHigh, std::vector<uint8_t>(static_cast<size_t>(kWide) * kHigh * 4, 0)};
    const size_t frames = pcm.Frames();
    for (int x = 0; x < kWide; ++x) {
        const size_t from = frames * x / kWide, to = std::max(from + 1, frames * (x + 1) / kWide);
        int          low = 0, high = 0;
        for (size_t i = from * pcm.channels; i < std::min(to, frames) * pcm.channels; ++i)
            low = std::min<int>(low, pcm.samples[i]), high = std::max<int>(high, pcm.samples[i]);
        const int top    = kHigh / 2 - 1 - high * (kHigh / 2 - 8) / 32768;
        const int bottom = kHigh / 2 + 1 - low * (kHigh / 2 - 8) / 32768;
        for (int y = top; y <= bottom; ++y) {
            uint8_t* p = &out.picture.rgba[(static_cast<size_t>(y) * kWide + x) * 4];
            p[0] = 0x5f, p[1] = 0xd0, p[2] = 0xc5, p[3] = 255;
        }
    }
}

// ---- scenes and text

size_t CountOf(const std::string& text, const std::string& part) {
    size_t count = 0;
    for (size_t at = text.find(part); at != std::string::npos;
         at        = text.find(part, at + part.size()))
        ++count;
    return count;
}

void Words(AssetFile& out, const fs::path& path) {
    constexpr size_t kMost = 32 * 1024;
    const auto       bytes = Bytes(path);
    out.text.assign(bytes.begin(),
                    bytes.begin() + static_cast<ptrdiff_t>(std::min(bytes.size(), kMost)));
    std::erase(out.text, '\r');
    std::replace(out.text.begin(), out.text.end(), '\0', ' ');
    const auto lines = std::count(bytes.begin(), bytes.end(), '\n');
    out.facts.push_back({"Lines", Count(static_cast<size_t>(lines) +
                                        (bytes.empty() || bytes.back() == '\n' ? 0 : 1))});
    if (bytes.size() > kMost) out.text += "\n...";
}

}  // namespace

AssetLook LookOf(const fs::path& path, bool folder) {
    if (folder) return {ui::Icon::Folder, se::theme::Accent, "Folder"};
    const std::string e = ExtensionOf(path);
    if (OneOf(e, {".mstscene"})) return {ui::Icon::Scene, se::theme::Accent, "Scene"};
    if (OneOf(e, {".mstmap"})) return {ui::Icon::Scene, se::theme::TextMuted, "Map"};
    if (OneOf(e, {".fbx", ".gltf", ".glb", ".obj"}))
        return {ui::Icon::Model, se::theme::AxisZ, "Model"};
    if (OneOf(e, {".mstmat"})) return {ui::Icon::Material, se::theme::AxisY, "Material"};
    if (OneOf(e, {se::anim::GraphAsset::kExtension}))
        return {ui::Icon::Person, se::theme::Hex(0xf78c6c), "Animation graph"};
    if (OneOf(e, {".png", ".jpg", ".jpeg", ".tga", ".hdr", ".psd", ".exr", ".bmp", ".ktx", ".dds"}))
        return {ui::Icon::Image, se::theme::Hex(0xc792ea), "Image"};
    if (OneOf(e, {".wav", ".ogg", ".mp3", ".flac"}))
        return {ui::Icon::Sound, se::theme::Hex(0x5fd0c5), "Sound"};
    if (OneOf(e, {".cpp", ".h", ".hpp", ".vert", ".frag", ".comp", ".glsl", ".json", ".cfg", ".rml",
                  ".rcss", ".txt", ".md"}))
        return {ui::Icon::Code, se::theme::TextMuted, "Text"};
    return {ui::Icon::File, se::theme::TextMuted, "File"};
}

bool HasPreview(const fs::path& path) {
    return OneOf(ExtensionOf(path),
                 {".mstscene", ".fbx", ".gltf", ".glb", ".obj", ".mstmat", ".png", ".jpg", ".jpeg",
                  ".tga", ".hdr", ".psd", ".bmp", ".wav", ".ogg"});
}

AssetFile ReadAsset(const fs::path& path, int longest) {
    AssetFile         out;
    const std::string e = ExtensionOf(path);
    try {
        if (OneOf(e, {".png", ".jpg", ".jpeg", ".tga", ".hdr", ".psd", ".bmp"})) {
            Image(out, path, longest);
        } else if (OneOf(e, {".fbx", ".gltf", ".glb", ".obj"})) {
            Model(out, path);
        } else if (OneOf(e, {".mstmat"})) {
            Material(out, path);
        } else if (OneOf(e, {".wav", ".ogg"})) {
            Sound(out, path);
        } else if (OneOf(e, {".mstscene"})) {
            const auto bytes = Bytes(path);
            out.facts.push_back(
                {"Entities", Count(CountOf({bytes.begin(), bytes.end()}, "\"components\""))});
        } else if (OneOf(e, {se::anim::GraphAsset::kExtension})) {
            se::anim::GraphAsset graph;
            std::string          error;
            if (!se::anim::GraphAsset::Load(path, graph, &error)) {
                out.facts.push_back({"Cannot be read", error});
                return out;
            }
            if (!graph.model.empty()) out.facts.push_back({"Shown on", graph.model});
            out.facts.push_back({"Nodes", Count(graph.nodes.size())});
            std::string names;
            for (const auto& p : graph.parameters) names += (names.empty() ? "" : ", ") + p.name;
            if (!names.empty()) out.facts.push_back({"Parameters", names});
        } else if (LookOf(path, false).icon == ui::Icon::Code) {
            Words(out, path);
        }
    } catch (const std::exception&) {
        out = {};  // (a damaged file, or one too large for the memory: only its icon)
    }
    return out;
}

ShapeView StillOf(const Shape& shape) {
    ShapeView view;
    if (shape.clips.size() == 1 || (shape.parts.empty() && !shape.clips.empty()))
        view.clip = 0, view.seconds = shape.clips[0]->GetDurationInSeconds() * 0.4f;
    return view;
}

std::string SizeOfFile(uintmax_t bytes) {
    if (bytes < 1024) return Text("%d bytes", static_cast<int>(bytes));
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) return Text("%.0f KB", kb);
    return kb < 1024.0 * 1024.0 ? Text("%.1f MB", kb / 1024.0) : Text("%.2f GB", kb / 1048576.0);
}

}  // namespace mst
