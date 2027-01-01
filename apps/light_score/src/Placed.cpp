#include "Placed.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace light_score {
namespace {

using glm::vec2;
using glm::vec3;
using glm::vec4;
using se::bake::Mesh;

struct Vertex {
    vec3 position, normal;
    vec2 uv;
};
static_assert(sizeof(Vertex) == 32);

struct Shape {
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> index;
};

class Bytes {
   public:
    explicit Bytes(const std::filesystem::path& path) : file_(path, std::ios::binary) {
        if (!file_) throw std::runtime_error("cannot read " + path.string());
    }
    template <typename T>
    std::vector<T> Read(size_t count, uint64_t offset) {
        std::vector<T> values(count);
        file_.seekg(static_cast<std::streamoff>(offset));
        file_.read(reinterpret_cast<char*>(values.data()),
                   static_cast<std::streamsize>(count * sizeof(T)));
        if (!file_) throw std::runtime_error("the scene's numbers end too soon");
        return values;
    }

   private:
    std::ifstream file_;
};

vec3 Three(std::istream& line) {
    vec3 v;
    line >> v.x >> v.y >> v.z;
    return v;
}

se::bake::Texture Picture(std::istream& line, Bytes& bytes) {
    se::bake::Texture picture;
    uint64_t          offset = 0;
    line >> picture.width >> picture.height >> offset;
    picture.texels = bytes.Read<vec4>(static_cast<size_t>(picture.width) * picture.height, offset);
    return picture;
}

void Append(Mesh& mesh, const Shape& shape, const glm::mat4& to) {
    const auto      first = static_cast<uint32_t>(mesh.position.size());
    const glm::mat3 turn  = glm::transpose(glm::inverse(glm::mat3(to)));
    for (const Vertex& v : shape.vertices) {
        mesh.position.push_back(vec3(to * vec4(v.position, 1.0f)));
        mesh.normal.push_back(glm::normalize(turn * v.normal));
        mesh.uv.push_back(v.uv);
    }
    for (const uint32_t i : shape.index) mesh.index.push_back(first + i);
}

Mesh Unrolled(const Shape& shape, const std::vector<glm::mat4>& copies, int material) {
    Mesh mesh;
    mesh.material = material;
    mesh.smooth   = true;
    mesh.position.reserve(shape.vertices.size() * copies.size());
    mesh.normal.reserve(shape.vertices.size() * copies.size());
    mesh.uv.reserve(shape.vertices.size() * copies.size());
    mesh.index.reserve(shape.index.size() * copies.size());
    for (const glm::mat4& to : copies) Append(mesh, shape, to);
    return mesh;
}

// The lines of one file, each kind with what it adds to the scene.
class Reader {
   public:
    explicit Reader(const std::filesystem::path& path) : bytes_(path.string() + ".bin") {}

    void Line(const std::string& kind, std::istream& line) {
        if (kind == "name") line >> scene_.name;
        else if (kind == "camera") ReadCamera(line);
        else if (kind == "sun") ReadSun(line);
        else if (kind == "sky") scene_.sky = Picture(line, bytes_);
        else if (kind == "texture") scene_.Add(Picture(line, bytes_));
        else if (kind == "material") ReadMaterial(line);
        else if (kind == "mesh") ReadMesh(line);
        else if (kind == "place") ReadPlace(line);
        else throw std::runtime_error("what is " + kind);
        if (!line) throw std::runtime_error("a line of kind " + kind + " is too short");
    }
    PlacedScene Take() { return {std::move(scene_), std::move(cameras_)}; }

   private:
    void ReadCamera(std::istream& line) {
        std::string name;
        line >> name;
        se::bake::Camera& camera = cameras_[name];
        camera.from = Three(line), camera.at = Three(line);
        line >> camera.fov;
    }
    void ReadSun(std::istream& line) {
        scene_.sun.to = Three(line);
        line >> scene_.sun.radius;
        scene_.sun.irradiance = Three(line);
    }
    void ReadMaterial(std::istream& line) {
        se::bake::Material material;
        int                cutout = 0;
        material.albedo           = Three(line);
        line >> material.texture >> cutout;
        material.cutout = cutout != 0;
        scene_.Add(std::move(material));
    }
    void ReadMesh(std::istream& line) {
        size_t   vertices = 0, indices = 0;
        uint64_t from = 0, order = 0;
        line >> vertices >> from >> indices >> order;
        shapes_.push_back({bytes_.Read<Vertex>(vertices, from), bytes_.Read<uint32_t>(indices, order)});
    }
    void ReadPlace(std::istream& line) {
        size_t   shape = 0, copies = 0;
        int      material = 0;
        uint64_t from     = 0;
        line >> shape >> material >> copies >> from;
        scene_.meshes.push_back(Unrolled(shapes_.at(shape), bytes_.Read<glm::mat4>(copies, from), material));
    }

    Bytes                                   bytes_;
    se::bake::Scene                         scene_;
    std::map<std::string, se::bake::Camera> cameras_;
    std::vector<Shape>                      shapes_;
};

}  // namespace

PlacedScene ReadPlaced(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("cannot read " + path.string());
    Reader      reader(path);
    std::string text;
    while (std::getline(file, text)) {
        std::istringstream line(text);
        std::string        kind;
        if (line >> kind) reader.Line(kind, line);
    }
    return reader.Take();
}

}  // namespace light_score
