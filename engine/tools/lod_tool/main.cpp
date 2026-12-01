// se_lod_tool - builds the levels of detail of a model file (engine/renderer/MeshLod.h).
//
//   se_lod_tool <model file> [--ratios 0.5,0.25,0.12,0.05] [--max-error 0.05] [--lock-border]
//               [--fov 60] [--height 1080] [--pixels 1] [--out <folder>]
//
// For every mesh in the file it prints each level's triangles, how far its surface strays from
// the original's (in the file's units) and the distance from which that is no more than
// `--pixels` of a picture `--height` pixels tall seen through a lens of `--fov` degrees: the
// distance from which the level can be drawn in the original's place without it showing.
// With --out, each level is written as a Wavefront .obj (positions and normals) to look at.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include "engine/renderer/MeshLod.h"

namespace {

void WriteObj(const std::filesystem::path& file, const aiMesh& mesh, const std::vector<uint32_t>& indices) {
    std::ofstream out(file);
    out << "# " << indices.size() / 3 << " triangles\n";
    for (unsigned v = 0; v < mesh.mNumVertices; ++v) out << "v " << mesh.mVertices[v].x << ' ' << mesh.mVertices[v].y << ' ' << mesh.mVertices[v].z << '\n';
    if (mesh.HasNormals()) {
        for (unsigned v = 0; v < mesh.mNumVertices; ++v) out << "vn " << mesh.mNormals[v].x << ' ' << mesh.mNormals[v].y << ' ' << mesh.mNormals[v].z << '\n';
    }
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        out << 'f';
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = indices[i + static_cast<size_t>(k)] + 1;
            if (mesh.HasNormals()) out << ' ' << v << "//" << v;
            else out << ' ' << v;
        }
        out << '\n';
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: se_lod_tool <model file> [--ratios a,b,c] [--max-error e] [--lock-border] [--fov deg] [--height px] [--pixels p] [--out folder]\n");
        return 2;
    }
    se::MeshLodOptions options;
    float              fov = 60.0f, height = 1080.0f, pixels = 1.0f;
    std::string        outDir;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto              next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--ratios") {
            options.Ratios.clear();
            std::stringstream list(next());
            std::string       item;
            while (std::getline(list, item, ',')) options.Ratios.push_back(static_cast<float>(std::atof(item.c_str())));
        } else if (a == "--max-error") {
            options.MaxError = static_cast<float>(std::atof(next().c_str()));
        } else if (a == "--lock-border") {
            options.LockBorder = true;
        } else if (a == "--fov") {
            fov = static_cast<float>(std::atof(next().c_str()));
        } else if (a == "--height") {
            height = static_cast<float>(std::atof(next().c_str()));
        } else if (a == "--pixels") {
            pixels = static_cast<float>(std::atof(next().c_str()));
        } else if (a == "--out") {
            outDir = next();
        } else {
            std::printf("unknown option %s\n", a.c_str());
            return 2;
        }
    }
    Assimp::Importer importer;
    const aiScene*   scene = importer.ReadFile(argv[1], aiProcess_Triangulate | aiProcess_JoinIdenticalVertices | aiProcess_GenSmoothNormals);
    if (!scene || scene->mNumMeshes == 0) {
        std::printf("could not read %s: %s\n", argv[1], importer.GetErrorString());
        return 1;
    }
    if (!outDir.empty()) std::filesystem::create_directories(outDir);
    const float fovRad = fov * 3.14159265f / 180.0f;
    size_t      all = 0, coarsest = 0;
    std::printf("%s: %u meshes (a level may be drawn from the distance given: its error is then under %.2g px of %g px, lens %g deg)\n", argv[1], scene->mNumMeshes, pixels, height, fov);
    for (unsigned m = 0; m < scene->mNumMeshes; ++m) {
        const aiMesh&         mesh = *scene->mMeshes[m];
        std::vector<uint32_t> indices;
        for (unsigned f = 0; f < mesh.mNumFaces; ++f) {
            if (mesh.mFaces[f].mNumIndices != 3) continue;
            for (int k = 0; k < 3; ++k) indices.push_back(mesh.mFaces[f].mIndices[k]);
        }
        if (indices.empty()) continue;
        se::MeshLodOptions o = options;
        if (mesh.HasNormals()) o.Normals = &mesh.mNormals[0].x, o.NormalStride = sizeof(aiVector3D);
        const auto levels = se::MeshLod::Build(&mesh.mVertices[0].x, mesh.mNumVertices, sizeof(aiVector3D), indices.data(), indices.size(), o);
        const std::string name = mesh.mName.length > 0 ? mesh.mName.C_Str() : ("mesh" + std::to_string(m));
        std::printf("  %-32s level 0  %8zu triangles\n", name.c_str(), indices.size() / 3);
        all += indices.size() / 3;
        size_t last = indices.size() / 3;
        if (!outDir.empty()) WriteObj(std::filesystem::path(outDir) / (name + "_lod0.obj"), mesh, indices);
        for (size_t l = 0; l < levels.size(); ++l) {
            last = levels[l].Indices.size() / 3;
            std::printf("  %-32s level %zu  %8zu triangles  error %10.5f  from %9.2f\n", "", l + 1, last, levels[l].Error, se::MeshLod::Distance(levels[l].Error, fovRad, height, pixels));
            if (!outDir.empty()) WriteObj(std::filesystem::path(outDir) / (name + "_lod" + std::to_string(l + 1) + ".obj"), mesh, levels[l].Indices);
        }
        coarsest += last;
    }
    std::printf("  all: %zu triangles, %zu at the coarsest levels\n", all, coarsest);
    return 0;
}
