#include "engine/impostor/PlantBake.h"

#include <algorithm>
#include <filesystem>
#include <optional>

#include "engine/core/DiskCache.h"
#include "engine/renderer/Texture.h"

namespace se::impostor {

namespace {

namespace fs = std::filesystem;

constexpr const char* kKind    = "octahedral";
constexpr uint32_t    kVersion = 1;  // goes up with any change to the photographs, SpreadOut or MeasureStrips
constexpr int         kSpread  = 8;  // texels the normals and depths go past the outline, for the filters that read across it

// Each empty texel the mean of its covered neighbours, kSpread times over.
void SpreadOut(AtlasPixels& atlas) {
    const int         n = atlas.size;
    std::vector<char> known(static_cast<size_t>(n) * n);
    for (size_t i = 0; i < known.size(); ++i) known[i] = atlas.colour[i * 4 + 3] > 0;
    std::vector<size_t> added;
    for (int pass = 0; pass < kSpread; ++pass) {
        added.clear();
        for (int y = 1; y + 1 < n; ++y)
            for (int x = 1; x + 1 < n; ++x) {
                const size_t at = static_cast<size_t>(y) * n + x;
                if (known[at]) continue;
                int sum[4] = {}, count = 0;
                for (const size_t from : {at - 1, at + 1, at - n, at + n}) {
                    if (!known[from]) continue;
                    for (int c = 0; c < 4; ++c) sum[c] += atlas.normalDepth[from * 4 + c];
                    ++count;
                }
                if (count == 0) continue;
                for (int c = 0; c < 4; ++c) atlas.normalDepth[at * 4 + c] = static_cast<uint8_t>(sum[c] / count);
                added.push_back(at);
            }
        for (const size_t at : added) known[at] = 1;
    }
}

bool AddFile(Hasher& key, const std::string& file) {
    uint64_t bytes = 0;
    if (!DiskCache::FileHash(file, bytes)) return false;
    key.Pod(bytes);
    return true;
}

// The model's file and the binary ones beside it, where a glTF keeps its vertices.
bool AddModel(Hasher& key, const std::string& file) {
    if (file.empty() || !AddFile(key, file)) return false;
    std::error_code          ec;
    std::vector<std::string> beside;
    for (const auto& entry : fs::directory_iterator(fs::path(file).parent_path(), ec))
        if (entry.path().extension() == ".bin") beside.push_back(entry.path().string());
    std::sort(beside.begin(), beside.end());
    return !ec && std::all_of(beside.begin(), beside.end(), [&](const std::string& path) { return AddFile(key, path); });
}

bool AddLook(Hasher& key, const TextureMaterial& look) {
    key.Pod(look.BaseColor).Pod(look.AlphaCutoff);
    for (const auto* picture : {&look.Albedo, &look.Normal}) {
        key.Pod(*picture != nullptr);
        if (*picture && !AddFile(key, (*picture)->GetPath())) return false;
    }
    return true;
}

// None: the sources cannot all be read, and a bake kept without them could outlive a change to them.
std::optional<uint64_t> KeyOf(const Plant& plant, const PlantBakeOptions& o) {
    Hasher key;
    if (!AddModel(key, o.file)) return std::nullopt;
    key.Pod(plant.center).Pod(plant.radius).Pod(static_cast<uint64_t>(plant.triangles));
    for (const PlantPart& part : plant.parts)
        if (!AddLook(key, *part.look)) return std::nullopt;
    const StripOptions& c = o.card;
    key.Pod(o.side).Pod(o.atlas).Pod(AtlasBaker::kSamples).Pod(AtlasBaker::kFieldReach);
    key.Pod(c.strips).Pod(c.blended).Pod(c.relief).Pod(c.cutoff).Pod(c.field).Pod(c.soft).Pod(c.sharp);
    return key.Value();
}

bool Load(uint64_t key, PlantBake& bake) {
    const CacheBlob blob = DiskCache::Open(kKind, kVersion, key);
    if (!blob) return false;
    BlobReader in(blob.Data(), blob.Size());
    AtlasPixels& p = bake.pixels;
    in.Pod(bake.halfWidth), in.Pod(p.size), in.Pod(p.frame), in.Vec(p.colour), in.Vec(p.normalDepth);
    in.Pod(bake.strips.across), in.Pod(bake.strips.area), in.Vec(bake.strips.strips);
    bake.fromDisk = in.AtEnd();
    return bake.fromDisk;
}

void Store(uint64_t key, const PlantBake& bake) {
    BlobWriter         out;
    const AtlasPixels& p = bake.pixels;
    out.Pod(bake.halfWidth), out.Pod(p.size), out.Pod(p.frame), out.Vec(p.colour), out.Vec(p.normalDepth);
    out.Pod(bake.strips.across), out.Pod(bake.strips.area), out.Vec(bake.strips.strips);
    DiskCache::Write(kKind, kVersion, key, out.bytes.data(), out.bytes.size());
}

}  // namespace

PlantBake Develop(const AtlasBaker& baker, const StripOptions& o) {
    PlantBake bake;
    bake.pixels = {baker.Read(AtlasBaker::kColour), baker.Read(AtlasBaker::kNormalDepth), baker.Pixels(), baker.FramePixels()};
    SpreadOut(bake.pixels);
    bake.strips    = MeasureStrips(bake.pixels, baker.Grid(), o);
    bake.halfWidth = baker.HalfWidth();
    return bake;
}

PlantBake BakePlant(const Plant& plant, const PlantBakeOptions& o) {
    const std::optional<uint64_t> key = KeyOf(plant, o);
    PlantBake                     bake;
    if (key && Load(*key, bake)) return bake;
    Texture::FinishLoads();
    AtlasBaker baker;
    baker.Start(plant, ViewGrid(o.side, Dome::Upper), o.atlas, o.card.field ? Alpha::Distance : Alpha::Share);
    while (!baker.Done()) baker.Step(plant);
    bake = Develop(baker, o.card);
    if (key) Store(*key, bake);
    return bake;
}

}  // namespace se::impostor
