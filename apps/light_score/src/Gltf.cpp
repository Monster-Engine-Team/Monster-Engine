#include "Gltf.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace light_score {
namespace {

using se::bake::Mesh;

constexpr int kFloat = 5126, kUint = 5125;  // glTF's component types

// What every mesh adds to.
struct Buffer {
    std::ostringstream views, accessors;
    std::string        bytes;
    int                count = 0;

    template <typename T>
    int Add(const std::vector<T>& values, const char* type, int component,
            const std::string& more = "") {
        const char* comma = count ? ", " : "";
        const auto  size  = values.size() * sizeof(T);
        views << comma << "{\"buffer\": 0, \"byteOffset\": " << bytes.size()
              << ", \"byteLength\": " << size << "}";
        accessors << comma << "{\"bufferView\": " << count << ", \"componentType\": " << component
                  << ", \"count\": " << values.size() << ", \"type\": \"" << type << "\"" << more
                  << "}";
        bytes.append(reinterpret_cast<const char*>(values.data()), size);
        return count++;
    }
};

std::string List(const glm::vec3& v) {
    std::ostringstream text;
    text.precision(9);
    text << "[" << v.x << ", " << v.y << ", " << v.z << "]";
    return text.str();
}

std::string Limits(const std::vector<glm::vec3>& positions) {
    glm::vec3 low = positions.front(), high = low;
    for (const glm::vec3& p : positions) low = glm::min(low, p), high = glm::max(high, p);
    return ", \"min\": " + List(low) + ", \"max\": " + List(high);
}

void Save(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file) throw std::runtime_error("cannot write " + path.string());
}

}  // namespace

void WriteGltf(const se::bake::Scene& scene, const std::filesystem::path& path) {
    Buffer             buffer;
    std::ostringstream meshes, nodes, roots, materials;
    for (size_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& mesh     = scene.meshes[i];
        const char* comma    = i ? ", " : "";
        const int   position = buffer.Add(mesh.position, "VEC3", kFloat, Limits(mesh.position)),
                  normal     = buffer.Add(mesh.normal, "VEC3", kFloat);
        const int uv         = buffer.Add(mesh.uv, "VEC2", kFloat),
                  index      = buffer.Add(mesh.index, "SCALAR", kUint);
        meshes << comma << "{\"name\": \"" << mesh.name
               << "\", \"primitives\": [{\"attributes\": {\"POSITION\": " << position
               << ", \"NORMAL\": " << normal << ", \"TEXCOORD_0\": " << uv
               << "}, \"indices\": " << index << ", \"material\": " << mesh.material << "}]}";
        nodes << comma << "{\"mesh\": " << i << ", \"name\": \"" << mesh.name << "\"}";
        roots << comma << i;
    }
    for (size_t i = 0; i < scene.materials.size(); ++i) {
        const std::string colour = List(scene.materials[i].albedo);
        materials << (i ? ", " : "") << "{\"name\": \"" << scene.materials[i].name
                  << "\", \"pbrMetallicRoughness\": {\"baseColorFactor\": "
                  << colour.substr(0, colour.size() - 1)
                  << ", 1], \"metallicFactor\": 0, \"roughnessFactor\": 1}, \"extensions\": "
                     "{\"KHR_materials_specular\": {\"specularFactor\": 0}}}";
    }
    std::filesystem::path bytes = path;
    bytes.replace_extension(".bin");
    std::ostringstream text;
    text << "{\"asset\": {\"version\": \"2.0\"}, \"extensionsUsed\": [\"KHR_materials_specular\"], "
            "\"scene\": 0, \"scenes\": [{\"nodes\": ["
         << roots.str() << "]}], \"nodes\": [" << nodes.str() << "], \"meshes\": [" << meshes.str()
         << "], \"materials\": [" << materials.str() << "], \"accessors\": ["
         << buffer.accessors.str() << "], \"bufferViews\": [" << buffer.views.str()
         << "], \"buffers\": [{\"byteLength\": " << buffer.bytes.size() << ", \"uri\": \""
         << bytes.filename().string() << "\"}]}\n";
    Save(path, text.str());
    Save(bytes, buffer.bytes);
}

}  // namespace light_score
