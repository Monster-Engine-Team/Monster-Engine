#include "engine/animation/SkinFit.h"

#include <algorithm>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/resources/ModelData.h"

namespace se::anim {

namespace {

constexpr const char* kKind    = "skinrepair";
constexpr uint32_t    kVersion = 1;  // of what is written and of what RepairSkin does: raise it when either changes

struct Skinning {
    int   bones[MAX_BONE_INFLUENCE];
    float weights[MAX_BONE_INFLUENCE];
};
static_assert(sizeof(Skinning) == 8 * MAX_BONE_INFLUENCE && sizeof(SkinnedVertex) == 56 + sizeof(Skinning));  // (no padding in what is hashed)

uint64_t KeyOf(const SkinnedModelData& data, const RetargetBody& body) {
    Hasher h;
    for (const SkinnedSubMeshData& mesh : data.SubMeshes) h.Vec(mesh.Vertices).Vec(mesh.Indices);
    for (const BoneInfo& bone : data.Bones) h.Str(bone.Name).Pod(bone.ParentIndex).Pod(bone.OffsetMatrix);
    for (const std::string& name : body.names) h.Str(name);
    h.Vec(body.parents).Pod(body.toBody).Pod(data.GlobalInverseTransform);
    for (const Joint& joint : body.rest) h.Pod(joint.pos).Pod(joint.rot);
    return h.Value();
}

bool Restore(const CacheBlob& blob, SkinnedModelData& data, SkinRepairs& done) {
    BlobReader            in(blob.Data(), blob.Size());
    std::vector<Skinning> skin;
    size_t                vertices = 0;
    for (const SkinnedSubMeshData& mesh : data.SubMeshes) vertices += mesh.Vertices.size();
    if (!in.Pod(done) || !in.Vec(skin) || !in.AtEnd() || skin.size() != vertices) return false;
    const Skinning* from = skin.data();
    for (SkinnedSubMeshData& mesh : data.SubMeshes)
        for (SkinnedVertex& v : mesh.Vertices) {
            std::copy_n(from->bones, MAX_BONE_INFLUENCE, v.BoneIds);
            std::copy_n(from->weights, MAX_BONE_INFLUENCE, v.BoneWeights);
            ++from;
        }
    return true;
}

void Keep(uint64_t key, const SkinnedModelData& data, const SkinRepairs& done) {
    std::vector<Skinning> skin;
    for (const SkinnedSubMeshData& mesh : data.SubMeshes)
        for (const SkinnedVertex& v : mesh.Vertices) {
            Skinning& to = skin.emplace_back();
            std::copy_n(v.BoneIds, MAX_BONE_INFLUENCE, to.bones);
            std::copy_n(v.BoneWeights, MAX_BONE_INFLUENCE, to.weights);
        }
    BlobWriter out;
    out.Pod(done);
    out.Vec(skin);
    DiskCache::Write(kKind, kVersion, key, out.bytes.data(), out.bytes.size());
}

}  // namespace

SkinRepairs RepairSkinOnce(SkinnedModelData& data, RetargetBody& body) {
    SE_LOAD_SCOPE("RepairSkinOnce");
    const uint64_t key = KeyOf(data, body);
    SkinRepairs    done;
    if (const CacheBlob blob = DiskCache::Open(kKind, kVersion, key); blob && Restore(blob, data, done)) {
        if (done.heels > 0) RetargetBody::FromModel(data, 0.0f, body);  // (its soles follow the skin: SettleFootWeights)
        return done;
    }
    done = RepairSkin(data, body);
    Keep(key, data, done);
    return done;
}

}  // namespace se::anim
