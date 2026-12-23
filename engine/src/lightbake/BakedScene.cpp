#include "engine/lightbake/BakedScene.h"

#include <filesystem>
#include <fstream>
#include <type_traits>

namespace se {
namespace {

constexpr uint32_t kMagic = 0x4b424553u, kVersion = 2;  // "SEBK"

// The same walk over the numbers writes them and reads them back.
struct Writer {
    std::ofstream file;
    bool          Good() const { return file.good(); }
    void          Bytes(const void* data, uint64_t size) { file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size)); }
    template <class T>
    void Size(const T& list) {
        const uint64_t count = list.size();
        Bytes(&count, sizeof count);
    }
};
struct Reader {
    std::ifstream file;
    uint64_t      left = 0;  // bytes of the file: no list may ask for more
    bool          good = true;
    bool          Good() const { return good; }
    void          Bytes(void* data, uint64_t size) {
        good = good && size <= left && file.read(static_cast<char*>(data), static_cast<std::streamsize>(size)).good();
        left -= good ? size : 0;
    }
    template <class T>
    void Size(T& list) {
        uint64_t count = 0;
        Bytes(&count, sizeof count);
        good = good && count <= left;
        list.resize(good ? count : 0);
    }
};

template <class F, class T>
void Walk(F& file, T& value) {
    using Plain = std::remove_const_t<T>;
    if constexpr (requires(Plain& list) { list.resize(0); list.data(); }) {
        using Each = typename Plain::value_type;
        file.Size(value);
        if constexpr (std::is_trivially_copyable_v<Each>)
            file.Bytes(value.data(), value.size() * sizeof(Each));
        else
            for (auto& one : value) Walk(file, one);
    } else if constexpr (requires(Plain& list) { list.fill(typename Plain::value_type{}); }) {
        for (auto& one : value) Walk(file, one);
    } else if constexpr (std::is_same_v<Plain, BakedMaterial>) {
        Walk(file, value.name), Walk(file, value.albedo), Walk(file, value.glow), Walk(file, value.texture), Walk(file, value.cutout);
    } else if constexpr (std::is_same_v<Plain, BakedTexture>) {
        Walk(file, value.width), Walk(file, value.height), Walk(file, value.texels);
    } else if constexpr (std::is_same_v<Plain, BakedMesh>) {
        Walk(file, value.name), Walk(file, value.material), Walk(file, value.source), Walk(file, value.position), Walk(file, value.normal), Walk(file, value.uv), Walk(file, value.index);
        Walk(file, value.lightUv), Walk(file, value.vertexLight), Walk(file, value.vertexLean);
    } else if constexpr (std::is_same_v<Plain, BakedScene>) {
        Walk(file, value.name), Walk(file, value.materials), Walk(file, value.textures), Walk(file, value.meshes);
        Walk(file, value.width), Walk(file, value.height), Walk(file, value.lean), Walk(file, value.light), Walk(file, value.leanMaps);
        Walk(file, value.sky), Walk(file, value.from), Walk(file, value.at), Walk(file, value.fov);
    } else {
        static_assert(std::is_trivially_copyable_v<Plain>);
        file.Bytes(&value, sizeof value);
    }
}

bool Fits(const BakedTexture& t) {
    return t.width >= 0 && t.height >= 0 && t.texels.size() == static_cast<size_t>(t.width) * static_cast<size_t>(t.height);
}

// Every number that points into a list points inside it.
bool Sound(const BakedScene& s) {
    if (s.lean > BakedLean::RgbSh || s.width < 0 || s.height < 0 || !Fits(s.sky)) return false;
    const size_t texels = static_cast<size_t>(s.width) * static_cast<size_t>(s.height), maps = static_cast<size_t>(BakedLeanMaps(s.lean));
    if (s.light.size() != texels) return false;
    for (size_t i = 0; i < maps; ++i)
        if (s.leanMaps[i].size() != texels) return false;
    for (const BakedTexture& t : s.textures)
        if (!Fits(t)) return false;
    for (const BakedMaterial& m : s.materials)
        if (m.texture >= static_cast<int32_t>(s.textures.size())) return false;
    for (const BakedMesh& m : s.meshes) {
        const size_t vertices = m.position.size();
        if (m.material < 0 || m.material >= static_cast<int32_t>(s.materials.size()) || m.normal.size() != vertices || m.uv.size() != vertices || m.index.size() % 3) return false;
        if (m.lightUv.empty()) {
            if (m.vertexLight.size() != vertices) return false;
            for (size_t i = 0; i < maps; ++i)
                if (m.vertexLean[i].size() != vertices) return false;
        } else if (m.lightUv.size() != vertices) {
            return false;
        }
        for (const uint32_t i : m.index)
            if (i >= vertices) return false;
    }
    return true;
}

}  // namespace

bool WriteBakedScene(const BakedScene& scene, const std::string& path) {
    if (!Sound(scene)) return false;
    Writer out{std::ofstream(path, std::ios::binary)};
    Walk(out, kMagic), Walk(out, kVersion), Walk(out, scene);
    out.file.close();
    return out.Good();
}

bool ReadBakedScene(const std::string& path, BakedScene& scene) {
    std::error_code error;
    const uint64_t  size = std::filesystem::file_size(path, error);
    if (error) return false;
    Reader   in{std::ifstream(path, std::ios::binary), size};
    uint32_t magic = 0, version = 0;
    Walk(in, magic), Walk(in, version);
    if (!in.Good() || magic != kMagic || version != kVersion) return false;
    BakedScene read;
    Walk(in, read);
    if (!in.Good() || in.left != 0 || !Sound(read)) return false;
    scene = std::move(read);
    return true;
}

}  // namespace se
