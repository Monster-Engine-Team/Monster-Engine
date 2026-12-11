#include "engine/resources/SceneEmitters.h"

#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <unordered_map>

namespace se {

namespace {

namespace fs = std::filesystem;

// A small picture of a map, linear (sRGB undone as the shader undoes it: power 2.2), its first
// row at the top. Empty when it cannot be read.
struct Picture {
    int                    w = 0, h = 0;
    std::vector<glm::vec3> texels;
    // At (u, v) with v up, as the meshes' coordinates are (the renderer lays pictures bottom first).
    glm::vec3 At(glm::vec2 uv) const {
        if (texels.empty()) return glm::vec3(1.0f);
        const float u = uv.x - std::floor(uv.x), v = uv.y - std::floor(uv.y);
        const int   x = std::clamp(static_cast<int>(u * static_cast<float>(w)), 0, w - 1);
        const int   y = std::clamp(static_cast<int>((1.0f - v) * static_cast<float>(h)), 0, h - 1);
        return texels[static_cast<size_t>(y) * w + x];
    }
};

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

glm::vec3 Rgb565(uint16_t c) {
    return {static_cast<float>((c >> 11) & 31) / 31.0f, static_cast<float>((c >> 5) & 63) / 63.0f, static_cast<float>(c & 31) / 31.0f};
}

// One BC1 colour block (also BC2's and BC3's colour half) into 16 texels, row by row.
void ColourBlock(const uint8_t* p, bool fourAlways, glm::vec3 out[16]) {
    const uint16_t c0 = static_cast<uint16_t>(p[0] | (p[1] << 8)), c1 = static_cast<uint16_t>(p[2] | (p[3] << 8));
    glm::vec3      pal[4] = {Rgb565(c0), Rgb565(c1)};
    if (c0 > c1 || fourAlways) {
        pal[2] = (2.0f * pal[0] + pal[1]) / 3.0f;
        pal[3] = (pal[0] + 2.0f * pal[1]) / 3.0f;
    } else {
        pal[2] = 0.5f * (pal[0] + pal[1]);
        pal[3] = glm::vec3(0.0f);
    }
    const uint32_t bits = U32(p + 4);
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (2 * i)) & 3];
}

Picture ReadSmall(const std::string& path, int most = 64) {
    Picture pic;
    if (path.empty()) return pic;
    std::string ext = fs::path(path).extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".dds") {
        std::ifstream f(path, std::ios::binary);
        uint8_t       h[128] = {};
        f.read(reinterpret_cast<char*>(h), sizeof h);
        if (f.gcount() != 128 || std::memcmp(h, "DDS ", 4) != 0) return pic;
        const uint32_t four = U32(h + 84);
        const bool     bc1 = four == 0x31545844u, bc3 = four == 0x35545844u, bc2 = four == 0x33545844u;  // DXT1, DXT5, DXT3
        if (!bc1 && !bc2 && !bc3) return pic;
        const size_t block  = bc1 ? 8 : 16;
        int          w      = static_cast<int>(U32(h + 16)), ht = static_cast<int>(U32(h + 12));
        const int    levels = (U32(h + 8) & 0x20000u) && U32(h + 28) ? static_cast<int>(U32(h + 28)) : 1;
        size_t       at     = 128;
        for (int l = 0; l + 1 < levels && std::max(w, ht) > most && std::min(w, ht) > 4; ++l) {
            at += static_cast<size_t>((w + 3) / 4) * ((ht + 3) / 4) * block;
            w = std::max(w / 2, 1), ht = std::max(ht / 2, 1);
        }
        const int            bw = (w + 3) / 4, bh = (ht + 3) / 4;
        std::vector<uint8_t> data(static_cast<size_t>(bw) * bh * block);
        f.seekg(static_cast<std::streamoff>(at));
        f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (static_cast<size_t>(f.gcount()) != data.size()) return pic;
        pic.w = bw * 4, pic.h = bh * 4;
        pic.texels.assign(static_cast<size_t>(pic.w) * pic.h, glm::vec3(0.0f));
        glm::vec3 t[16];
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx) {
                const uint8_t* p = data.data() + (static_cast<size_t>(by) * bw + bx) * block;
                ColourBlock(bc1 ? p : p + 8, !bc1, t);
                for (int i = 0; i < 16; ++i) pic.texels[static_cast<size_t>(by * 4 + i / 4) * pic.w + bx * 4 + i % 4] = t[i];
            }
    } else {
        int            n = 0;
        unsigned char* d = stbi_load(path.c_str(), &pic.w, &pic.h, &n, 3);
        if (!d) return Picture{};
        // Every few texels is enough for a mean over a triangle's middle.
        const int step = std::max(1, std::max(pic.w, pic.h) / most);
        const int w = pic.w / step, h = pic.h / step;
        pic.texels.resize(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const unsigned char* s = d + (static_cast<size_t>(y * step) * pic.w + x * step) * 3;
                pic.texels[static_cast<size_t>(y) * w + x] = glm::vec3(s[0], s[1], s[2]) / 255.0f;
            }
        stbi_image_free(d);
        pic.w = w, pic.h = h;
    }
    for (glm::vec3& c : pic.texels) c = glm::pow(c, glm::vec3(2.2f));
    return pic;
}

struct DisjointSet {
    std::vector<uint32_t> up;
    explicit DisjointSet(size_t n) : up(n) { std::iota(up.begin(), up.end(), 0u); }
    uint32_t Find(uint32_t x) {
        while (up[x] != x) x = up[x] = up[up[x]];
        return x;
    }
    void Join(uint32_t a, uint32_t b) {
        a = Find(a), b = Find(b);
        if (a != b) up[std::max(a, b)] = std::min(a, b);
    }
};

struct Tri {
    glm::vec3 center, normalArea;  // normal x area
    glm::vec3 power;               // radiance x area
    float     area;
    uint32_t  a, b, c;             // welded places
};

}  // namespace

std::vector<SceneEmitter> FindEmitters(const ImportedScene& scene, float merge, float darkest) {
    // Every island of glowing triangles in the scene (sums: area-weighted, divided at the end), and
    // the sphere round each.
    std::vector<SceneEmitter> islands;
    std::vector<glm::vec3>    centre;
    std::map<int, Picture>    maps;
    for (const ImportedMesh& mesh : scene.meshes) {
        if (mesh.material < 0 || mesh.material >= static_cast<int>(scene.materials.size())) continue;
        const ImportedMaterial& mat  = scene.materials[static_cast<size_t>(mesh.material)];
        const glm::vec3         tint = mat.emissiveColor * mat.emissiveStrength;
        if (mat.emissive.empty() && tint == glm::vec3(0.0f)) continue;
        if (!maps.count(mesh.material)) maps[mesh.material] = ReadSmall(mat.emissive);
        const Picture& pic = maps[mesh.material];

        // The triangles that glow, their corners welded by place.
        std::unordered_map<uint64_t, uint32_t> places;
        auto                                   place = [&](const glm::vec3& p) {
            const glm::ivec3 q = glm::ivec3(glm::round(p * 1.0e4f));
            const uint64_t   k = (static_cast<uint64_t>(q.x & 0x1FFFFF) << 42) | (static_cast<uint64_t>(q.y & 0x1FFFFF) << 21) |
                               static_cast<uint64_t>(q.z & 0x1FFFFF);
            return places.emplace(k, static_cast<uint32_t>(places.size())).first->second;
        };
        std::vector<Tri> tris;
        for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const uint32_t  i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
            const glm::vec3 p0 = mesh.positions[i0], p1 = mesh.positions[i1], p2 = mesh.positions[i2];
            const glm::vec3 n    = 0.5f * glm::cross(p1 - p0, p2 - p0);
            const float     area = glm::length(n);
            if (area <= 0.0f) continue;
            glm::vec3 glow = tint;
            if (!mesh.uvs.empty()) glow *= pic.At((mesh.uvs[i0] + mesh.uvs[i1] + mesh.uvs[i2]) / 3.0f);
            if (std::max(glow.x, std::max(glow.y, glow.z)) < darkest) continue;
            tris.push_back({(p0 + p1 + p2) / 3.0f, n, glow * area, area, place(p0), place(p1), place(p2)});
        }
        if (tris.empty()) continue;
        // Islands: triangles that share a corner.
        DisjointSet byPlace(places.size());
        for (const Tri& t : tris) byPlace.Join(t.a, t.b), byPlace.Join(t.a, t.c);
        std::unordered_map<uint32_t, size_t> islandOf;
        std::vector<glm::vec3>               lo, hi;
        const size_t                         first = islands.size();
        for (const Tri& t : tris) {
            auto [it, added] = islandOf.emplace(byPlace.Find(t.a), islands.size());
            if (added) {
                islands.push_back({});
                islands.back().material = mesh.material;
                lo.push_back(glm::vec3(1e30f)), hi.push_back(glm::vec3(-1e30f));
            }
            SceneEmitter& e = islands[it->second];
            e.position += t.center * t.area;
            e.facing += t.normalArea;
            e.radiance += t.power;
            e.area += t.area;
            e.triangles++;
            const size_t k = it->second - first;
            lo[k] = glm::min(lo[k], t.center), hi[k] = glm::max(hi[k], t.center);
        }
        for (size_t k = 0; k < lo.size(); ++k) {
            centre.push_back(0.5f * (lo[k] + hi[k]));
            islands[first + k].radius = 0.5f * glm::length(hi[k] - lo[k]);
        }
    }

    // Islands of one material whose spheres come within `merge` of each other: one lamp (a
    // lantern's panes, wherever the file put them). Sorted along x, so only near ones are tried.
    const size_t        n = islands.size();
    std::vector<size_t> byX(n);
    std::iota(byX.begin(), byX.end(), size_t(0));
    std::sort(byX.begin(), byX.end(), [&](size_t a, size_t b) { return centre[a].x < centre[b].x; });
    float widest = 0.0f;
    for (const SceneEmitter& e : islands) widest = std::max(widest, e.radius);
    DisjointSet together(n);
    for (size_t a = 0; a < n; ++a) {
        const size_t i = byX[a];
        for (size_t b = a + 1; b < n; ++b) {
            const size_t j = byX[b];
            if (centre[j].x - centre[i].x > islands[i].radius + widest + merge) break;
            if (islands[i].material != islands[j].material) continue;
            if (glm::length(centre[i] - centre[j]) - islands[i].radius - islands[j].radius < merge)
                together.Join(static_cast<uint32_t>(i), static_cast<uint32_t>(j));
        }
    }
    std::vector<SceneEmitter>            out;
    std::vector<glm::vec3>               lo, hi;
    std::unordered_map<uint32_t, size_t> lampOf;
    for (size_t i = 0; i < n; ++i) {
        auto [it, added] = lampOf.emplace(together.Find(static_cast<uint32_t>(i)), out.size());
        if (added) {
            out.push_back({});
            out.back().material = islands[i].material;
            lo.push_back(glm::vec3(1e30f)), hi.push_back(glm::vec3(-1e30f));
        }
        SceneEmitter& e = out[it->second];
        e.position += islands[i].position;
        e.facing += islands[i].facing;
        e.radiance += islands[i].radiance;
        e.area += islands[i].area;
        e.triangles += islands[i].triangles;
        lo[it->second] = glm::min(lo[it->second], centre[i] - glm::vec3(islands[i].radius));
        hi[it->second] = glm::max(hi[it->second], centre[i] + glm::vec3(islands[i].radius));
    }
    for (size_t k = 0; k < out.size(); ++k) {
        SceneEmitter& e = out[k];
        e.position /= e.area;
        e.radiance /= e.area;
        e.facing /= e.area;
        e.radius = 0.5f * glm::length(hi[k] - lo[k]);
    }
    return out;
}

}  // namespace se
