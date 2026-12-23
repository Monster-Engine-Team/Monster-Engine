#include "engine/lightbake/MapFile.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <type_traits>

namespace se::bake {
namespace {

constexpr char kMagic[8] = {'L', 'B', 'L', 'M', 'A', 'P', '0', '1'};
static_assert(sizeof(Arriving) == 31 * sizeof(float));

struct Section {
    std::vector<char> bytes;

    void Put(const void* from, size_t size) {
        const char* p = static_cast<const char*>(from);
        bytes.insert(bytes.end(), p, p + size);
    }
    template <class T>
    void Value(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        Put(&v, sizeof v);
    }
    template <class T>
    void List(const std::vector<T>& v) {
        Value(static_cast<uint64_t>(v.size()));
        Put(v.data(), v.size() * sizeof(T));
    }
};

struct Reading {
    const std::vector<char>& bytes;
    size_t                   at   = 0;
    bool                     good = true;

    void Get(void* to, size_t size) {
        good = good && size <= bytes.size() - at;
        if (!good) return;
        std::memcpy(to, bytes.data() + at, size);
        at += size;
    }
    template <class T>
    void Value(T& v) {
        Get(&v, sizeof v);
    }
    template <class T>
    void List(std::vector<T>& v) {
        uint64_t count = 0;
        Value(count);
        good = good && count <= (bytes.size() - at) / sizeof(T);
        if (!good) return;
        v.resize(count);
        Get(v.data(), count * sizeof(T));
    }
};

}  // namespace

bool WriteMap(const MapFile& f, const std::string& path) {
    const std::filesystem::path folder = std::filesystem::path(path).parent_path();
    if (!folder.empty()) std::filesystem::create_directories(folder);
    std::ofstream out(path, std::ios::binary);
    out.write(kMagic, sizeof kMagic);
    const auto write = [&](const char* name, const Section& s) {
        const uint64_t size = s.bytes.size();
        out.write(name, 4);
        out.write(reinterpret_cast<const char*>(&size), sizeof size);
        out.write(s.bytes.data(), static_cast<std::streamsize>(size));
    };
    Section room, unwrap, map, meshes, shadow, vertices;
    room.List(std::vector<char>(f.room.begin(), f.room.end()));
    unwrap.Value(f.unwrap.width), unwrap.Value(f.unwrap.height), unwrap.Value(f.unwrap.texelsPerMetre);
    unwrap.Value(static_cast<uint64_t>(f.unwrap.meshes.size()));
    for (const UnwrappedMesh& m : f.unwrap.meshes) unwrap.List(m.source), unwrap.List(m.index), unwrap.List(m.uv);
    map.Value(f.map.width), map.Value(f.map.height);
    map.List(f.map.texels), map.List(f.map.filled), map.List(f.normal);
    meshes.Value(static_cast<uint64_t>(f.meshes.size()));
    for (const Mesh& m : f.meshes) {
        meshes.List(std::vector<char>(m.name.begin(), m.name.end()));
        meshes.Value(m.material), meshes.Value(static_cast<uint8_t>(m.smooth));
        meshes.List(m.position), meshes.List(m.normal), meshes.List(m.uv), meshes.List(m.index);
    }
    shadow.List(f.shadow.share), shadow.List(f.shadow.lights);
    vertices.Value(static_cast<uint64_t>(f.unwrap.meshes.size()));
    for (size_t i = 0; i < f.unwrap.meshes.size(); ++i) {
        vertices.Value(static_cast<uint8_t>(f.unwrap.meshes[i].byVertex));
        vertices.List(i < f.map.vertices.size() ? f.map.vertices[i] : std::vector<Arriving>{});
        vertices.List(i < f.shadow.vertices.size() ? f.shadow.vertices[i] : std::vector<vec4>{});
    }
    write("ROOM", room), write("UNWR", unwrap), write("TEXL", map), write("MESH", meshes), write("SHAD", shadow), write("VERT", vertices);
    return out.good();
}

bool ReadMap(const std::string& path, MapFile& f) {
    f = MapFile{};
    std::ifstream in(path, std::ios::binary);
    char          magic[8] = {};
    in.read(magic, sizeof magic);
    if (!in || std::memcmp(magic, kMagic, sizeof magic) != 0) return false;
    in.seekg(0, std::ios::end);
    const uint64_t end = static_cast<uint64_t>(in.tellg());
    in.seekg(sizeof magic);
    bool room = false, unwrap = false, map = false;
    for (uint64_t at = sizeof magic; at < end;) {
        char     name[4];
        uint64_t size = 0;
        in.read(name, 4);
        in.read(reinterpret_cast<char*>(&size), sizeof size);
        at += 4 + sizeof size;
        if (!in || size > end - at) return false;
        std::vector<char> bytes(size);
        in.read(bytes.data(), static_cast<std::streamsize>(size));
        at += size;
        if (!in) return false;
        Reading r{bytes};
        if (!std::memcmp(name, "ROOM", 4)) {
            std::vector<char> text;
            r.List(text);
            f.room.assign(text.begin(), text.end());
            room = r.good;
        } else if (!std::memcmp(name, "UNWR", 4)) {
            uint64_t meshes = 0;
            r.Value(f.unwrap.width), r.Value(f.unwrap.height), r.Value(f.unwrap.texelsPerMetre), r.Value(meshes);
            for (uint64_t i = 0; i < meshes && r.good; ++i) {
                UnwrappedMesh& m = f.unwrap.meshes.emplace_back();
                r.List(m.source), r.List(m.index), r.List(m.uv);
            }
            unwrap = r.good;
        } else if (!std::memcmp(name, "TEXL", 4)) {
            r.Value(f.map.width), r.Value(f.map.height);
            r.List(f.map.texels), r.List(f.map.filled), r.List(f.normal);
            const size_t count = static_cast<size_t>(f.map.width) * f.map.height;
            map = r.good && f.map.width > 0 && f.map.height > 0 && f.map.texels.size() == count && f.map.filled.size() == count && f.normal.size() == count;
        } else if (!std::memcmp(name, "MESH", 4)) {
            uint64_t count = 0;
            r.Value(count);
            for (uint64_t i = 0; i < count && r.good; ++i) {
                Mesh&             m = f.meshes.emplace_back();
                std::vector<char> text;
                uint8_t           smooth = 0;
                r.List(text), r.Value(m.material), r.Value(smooth);
                r.List(m.position), r.List(m.normal), r.List(m.uv), r.List(m.index);
                m.name.assign(text.begin(), text.end()), m.smooth = smooth != 0;
            }
            if (!r.good) return false;
        } else if (!std::memcmp(name, "VERT", 4)) {
            uint64_t count = 0;
            r.Value(count);
            if (!r.good || count != f.unwrap.meshes.size()) return false;
            f.map.vertices.resize(count), f.shadow.vertices.resize(count);
            bool any = false;
            for (uint64_t i = 0; i < count; ++i) {
                uint8_t byVertex = 0;
                r.Value(byVertex), r.List(f.map.vertices[i]), r.List(f.shadow.vertices[i]);
                f.unwrap.meshes[i].byVertex = byVertex != 0;
                any                         = any || byVertex;
            }
            if (!r.good) return false;
            if (!any) f.map.vertices.clear(), f.shadow.vertices.clear();
        } else if (!std::memcmp(name, "SHAD", 4)) {
            r.List(f.shadow.share), r.List(f.shadow.lights);
            if (!r.good) return false;
        }
    }
    f.shadow.width = f.map.width, f.shadow.height = f.map.height;
    for (size_t i = 0; i < f.unwrap.meshes.size(); ++i) {
        const UnwrappedMesh& m = f.unwrap.meshes[i];
        if (m.uv.size() != (m.byVertex ? 0 : m.source.size())) return false;
        if (f.map.vertices.empty()) continue;
        const size_t lit = m.byVertex ? m.source.size() : 0;
        if (f.map.vertices[i].size() != lit || (!f.shadow.vertices[i].empty() && f.shadow.vertices[i].size() != lit)) return false;
    }
    if (!f.shadow.lights.empty() && f.shadow.share.size() != f.map.texels.size()) return false;
    if (!f.meshes.empty() && f.meshes.size() != f.unwrap.meshes.size()) return false;
    return room && unwrap && map && f.unwrap.width == f.map.width && f.unwrap.height == f.map.height;
}

}  // namespace se::bake
