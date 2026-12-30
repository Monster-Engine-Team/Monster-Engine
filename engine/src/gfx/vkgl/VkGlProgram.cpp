// GL programs on Vulkan: GLSL compiled by glslang under its relaxed Vulkan rules (loose uniforms
// gathered in one default uniform block shared by the stages), the SPIR-V read back for bindings,
// block layout and vertex inputs, and shader objects made from it.
#if SE_HAS_VULKAN
#include <glslang/Public/ResourceLimits.h>
#include <glslang/build_info.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <unordered_set>

#include "VkGlCore.h"
#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/Log.h"

namespace se::vkgl {

namespace {

// --- SPIR-V reading --------------------------------------------------------------------------------

enum : uint32_t {
    OpName = 5, OpMemberName = 6, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypeMatrix = 24, OpTypeImage = 25, OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28,
    OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43, OpVariable = 59,
    OpFunction = 54, OpFunctionCall = 57, OpImageTexelPointer = 60, OpLoad = 61, OpStore = 62, OpCopyMemory = 63, OpAccessChain = 65,
    OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpCopyObject = 83, OpImageWrite = 99, OpImage = 100,
    OpAtomicLoad = 227, OpAtomicStore = 228, OpAtomicXor = 242,
};
enum : uint32_t { DecBlock = 2, DecBufferBlock = 3, DecArrayStride = 6, DecMatrixStride = 7, DecBuiltIn = 11,
                  DecLocation = 30, DecBinding = 33, DecSet = 34, DecOffset = 35 };
enum : uint32_t { ScUniformConstant = 0, ScInput = 1, ScUniform = 2, ScStorageBuffer = 12 };

struct SpvType {
    uint32_t op = 0;
    uint32_t a = 0, b = 0, c = 0;        // op-specific (component type, count, ...)
    std::vector<uint32_t> members;
    uint32_t imgDim = 0, imgDepth = 0, imgArrayed = 0, imgSampled = 0, imgFormat = 0;
};

struct Spv {
    std::unordered_map<uint32_t, std::string>                           names;
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, std::string>> memberNames;
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, uint32_t>> deco;  // id -> decoration -> value
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, std::unordered_map<uint32_t, uint32_t>>> memberDeco;
    std::unordered_map<uint32_t, SpvType>  types;
    std::unordered_map<uint32_t, uint32_t> constants;
    struct Var { uint32_t id, pointerType, storage; };
    std::vector<Var> vars;
    // Ids that function bodies reference. glslang keeps unused uniforms in the module (and in the
    // SPIR-V 1.4+ entry point interface) with an auto binding that can equal a used one's; GL drops
    // them, so reflection skips globals no function touches.
    std::unordered_set<uint32_t> used;

    explicit Spv(const std::vector<uint32_t>& w) {
        bool inFunction = false;
        for (size_t i = 5; i < w.size();) {
            const uint32_t op = w[i] & 0xFFFF, n = w[i] >> 16;
            if (n == 0) break;
            const uint32_t* o = w.data() + i + 1;
            if (op == OpFunction) inFunction = true;
            if (inFunction) used.insert(o, o + n - 1);
            switch (op) {
                case OpName: names[o[0]] = reinterpret_cast<const char*>(&o[1]); break;
                case OpMemberName: memberNames[o[0]][o[1]] = reinterpret_cast<const char*>(&o[2]); break;
                case OpDecorate: deco[o[0]][o[1]] = n > 3 ? o[2] : 1; break;
                case OpMemberDecorate: memberDeco[o[0]][o[1]][o[2]] = n > 4 ? o[3] : 1; break;
                case OpTypeBool: types[o[0]] = {op}; break;
                case OpTypeInt: types[o[0]] = {op, o[1], o[2]}; break;
                case OpTypeFloat: types[o[0]] = {op, o[1]}; break;
                case OpTypeVector: case OpTypeMatrix: types[o[0]] = {op, o[1], o[2]}; break;
                case OpTypeImage: {
                    SpvType t{op, o[1]};
                    t.imgDim = o[2]; t.imgDepth = o[3]; t.imgArrayed = o[4]; t.imgSampled = o[6]; t.imgFormat = o[7];
                    types[o[0]] = t;
                    break;
                }
                case OpTypeSampler: types[o[0]] = {op}; break;
                case OpTypeSampledImage: types[o[0]] = {op, o[1]}; break;
                case OpTypeArray: types[o[0]] = {op, o[1], o[2]}; break;
                case OpTypeRuntimeArray: types[o[0]] = {op, o[1]}; break;
                case OpTypeStruct: { SpvType t{op}; t.members.assign(o + 1, o + n - 1); types[o[0]] = t; break; }
                case OpTypePointer: types[o[0]] = {op, o[1], o[2]}; break;
                case OpConstant: constants[o[1]] = o[2]; break;
                case OpVariable: vars.push_back({o[1], o[0], o[2]}); break;
                default: break;
            }
            i += n;
        }
    }
    const SpvType& T(uint32_t id) const {
        static const SpvType none;
        auto it = types.find(id);
        return it == types.end() ? none : it->second;
    }
    uint32_t Deco(uint32_t id, uint32_t d, uint32_t fallback = ~0u) const {
        auto it = deco.find(id);
        if (it == deco.end()) return fallback;
        auto jt = it->second.find(d);
        return jt == it->second.end() ? fallback : jt->second;
    }
    uint32_t MemberDeco(uint32_t st, uint32_t m, uint32_t d, uint32_t fallback = 0) const {
        auto it = memberDeco.find(st);
        if (it == memberDeco.end()) return fallback;
        auto jt = it->second.find(m);
        if (jt == it->second.end()) return fallback;
        auto kt = jt->second.find(d);
        return kt == jt->second.end() ? fallback : kt->second;
    }
    std::string Name(uint32_t id) const {
        auto it = names.find(id);
        return it == names.end() ? std::string() : it->second;
    }
    std::string MemberName(uint32_t st, uint32_t m) const {
        auto it = memberNames.find(st);
        if (it == memberNames.end()) return {};
        auto jt = it->second.find(m);
        return jt == it->second.end() ? std::string() : jt->second;
    }
};

VkFormat StorageFormat(uint32_t f) {
    switch (f) {
        case 1: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case 2: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case 3: return VK_FORMAT_R32_SFLOAT;
        case 4: return VK_FORMAT_R8G8B8A8_UNORM;
        case 6: return VK_FORMAT_R32G32_SFLOAT;
        case 7: return VK_FORMAT_R16G16_SFLOAT;
        case 8: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case 9: return VK_FORMAT_R16_SFLOAT;
        case 10: return VK_FORMAT_R16G16B16A16_UNORM;
        case 11: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case 13: return VK_FORMAT_R8G8_UNORM;
        case 15: return VK_FORMAT_R8_UNORM;
        case 24: return VK_FORMAT_R32_SINT;
        case 30: return VK_FORMAT_R32G32B32A32_UINT;
        case 32: return VK_FORMAT_R8G8B8A8_UINT;
        case 33: return VK_FORMAT_R32_UINT;
        default: return VK_FORMAT_UNDEFINED;
    }
}

VkImageViewType ViewTypeOf(const SpvType& img) {
    switch (img.imgDim) {
        case 0: return img.imgArrayed ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        case 2: return VK_IMAGE_VIEW_TYPE_3D;
        case 3: return img.imgArrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
        default: return img.imgArrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    }
}

// Every leaf of a block member, GL names (`a[2].b`), with its place in the block.
void Flatten(const Spv& s, uint32_t typeId, uint32_t offset, const std::string& name, uint32_t arrayStride,
             uint32_t matrixStride, std::vector<UniformLeaf>& out) {
    const SpvType& t = s.T(typeId);
    if (t.op == OpTypeArray) {
        const uint32_t len    = s.constants.count(t.b) ? s.constants.at(t.b) : 1;
        const uint32_t stride = s.Deco(typeId, DecArrayStride, arrayStride);
        const SpvType& et     = s.T(t.a);
        if (et.op == OpTypeStruct || et.op == OpTypeArray) {
            for (uint32_t i = 0; i < len; ++i)
                Flatten(s, t.a, offset + i * stride, name + "[" + std::to_string(i) + "]", 0, matrixStride, out);
            return;
        }
        const size_t before = out.size();
        Flatten(s, t.a, offset, name, 0, matrixStride, out);
        if (out.size() == before + 1) {
            out.back().arraySize   = len;
            out.back().arrayStride = stride;
        }
        return;
    }
    if (t.op == OpTypeStruct) {
        for (uint32_t m = 0; m < t.members.size(); ++m) {
            const std::string mn = s.MemberName(typeId, m);
            Flatten(s, t.members[m], offset + s.MemberDeco(typeId, m, DecOffset),
                    name.empty() ? mn : name + "." + mn, 0, s.MemberDeco(typeId, m, DecMatrixStride, 16), out);
        }
        return;
    }
    UniformLeaf leaf;
    leaf.name         = name;
    leaf.offset       = offset;
    leaf.matrixStride = matrixStride;
    uint32_t scalarId = typeId;
    if (t.op == OpTypeMatrix) {
        leaf.columns     = t.b;
        const SpvType& c = s.T(t.a);
        leaf.rows        = c.b;
        scalarId         = c.a;
    } else if (t.op == OpTypeVector) {
        leaf.rows = t.b;
        scalarId  = t.a;
    }
    const SpvType& sc = s.T(scalarId);
    leaf.scalar = sc.op == OpTypeFloat ? 0 : sc.op == OpTypeBool ? 3 : (sc.op == OpTypeInt && sc.b) ? 1 : 2;
    out.push_back(leaf);
}

struct StageReflection {
    struct Res {
        ResKind         kind;
        uint32_t        binding, count;
        VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
        bool            shadow   = false;
        VkFormat        imageFormat = VK_FORMAT_UNDEFINED;
        std::string     name;
        uint32_t        blockType = 0;
        bool            written   = false;
    };
    std::vector<Res>         resources;
    std::vector<UniformLeaf> leaves;
    uint32_t                 defaultBlockSize = 0;
    std::vector<VertexInput> inputs;
};

uint32_t BlockSize(const Spv& s, uint32_t structId) {
    const SpvType& t = s.T(structId);
    uint32_t       size = 0;
    std::vector<UniformLeaf> leaves;
    Flatten(s, structId, 0, "", 0, 16, leaves);
    for (const auto& l : leaves) {
        const uint32_t elem = l.columns > 1 ? (l.columns - 1) * l.matrixStride + l.rows * 4 : l.rows * 4;
        const uint32_t end  = l.offset + (l.arraySize ? (l.arraySize - 1) * l.arrayStride : 0) + elem;
        size = std::max(size, end);
    }
    (void)t;
    return (size + 15) & ~15u;
}

// What of a fragment shader the counting of overdraw has to know, from its code: its text also has what its #ifdefs leave out.
void NoteFragment(Program& p, const std::vector<uint32_t>& words) {
    constexpr uint32_t kHeader = 5, kExecutionMode = 16, kDepthReplacing = 12, kImageWrite = 99, kFirstAtomic = 227, kLastAtomic = 242;
    constexpr uint32_t kKill = 252, kTerminate = 4416, kDemote = 5380;
    p.writesDepth = p.cutsOut = p.stores = false;
    for (size_t i = kHeader; i < words.size() && words[i] >> 16; i += words[i] >> 16) {
        const uint32_t op = words[i] & 0xffff;
        p.writesDepth |= op == kExecutionMode && words[i + 2] == kDepthReplacing;
        p.cutsOut |= op == kKill || op == kTerminate || op == kDemote;
        p.stores |= op == kImageWrite || (op >= kFirstAtomic && op <= kLastAtomic);
    }
}

// The variables a module stores into: each store, atomic and image write followed back to its variable. A variable handed to a
// function counts as written.
std::unordered_set<uint32_t> Written(const std::vector<uint32_t>& words) {
    constexpr size_t                       kHeader = 5;
    std::unordered_map<uint32_t, uint32_t> from;  // a pointer or loaded value -> what it came from
    std::unordered_set<uint32_t>           written;
    const auto                             root = [&](uint32_t id) {
        for (auto it = from.find(id); it != from.end(); it = from.find(id)) id = it->second;
        return id;
    };
    for (size_t i = kHeader; i < words.size() && words[i] >> 16; i += words[i] >> 16) {
        const uint32_t  op = words[i] & 0xFFFF, count = words[i] >> 16;
        const uint32_t* o  = &words[i] + 1;
        switch (op) {
            case OpAccessChain: case OpInBoundsAccessChain: case OpLoad: case OpCopyObject: case OpImage: case OpImageTexelPointer: from[o[1]] = o[2]; break;
            case OpStore: case OpCopyMemory: case OpImageWrite: case OpAtomicStore: written.insert(root(o[0])); break;
            case OpFunctionCall:
                for (uint32_t a = 3; a + 1 < count; ++a) written.insert(root(o[a]));
                break;
            default:
                if (op > OpAtomicLoad && op <= OpAtomicXor) written.insert(root(o[2]));
                break;
        }
    }
    return written;
}

StageReflection Reflect(const std::vector<uint32_t>& words, bool vertexStage) {
    Spv             s(words);
    StageReflection r;
    const auto      written = Written(words);
    for (const auto& v : s.vars) {
        if (!s.used.empty() && !s.used.count(v.id)) continue;
        const SpvType& ptr = s.T(v.pointerType);
        uint32_t       tid = ptr.b;
        uint32_t       count = 1;
        if (s.T(tid).op == OpTypeArray) {
            count = s.constants.count(s.T(tid).b) ? s.constants.at(s.T(tid).b) : 1;
            tid   = s.T(tid).a;
        } else if (s.T(tid).op == OpTypeRuntimeArray) {
            count = 1;
            tid   = s.T(tid).a;
        }
        const SpvType& t = s.T(tid);
        if (v.storage == ScInput && vertexStage) {
            if (s.Deco(v.id, DecBuiltIn) != ~0u) continue;
            const uint32_t loc = s.Deco(v.id, DecLocation);
            if (loc == ~0u) continue;
            VertexInput in;
            in.name     = s.Name(v.id);
            in.location = loc;
            uint32_t comps = 1, scalar = tid;
            if (t.op == OpTypeVector) { comps = t.b; scalar = t.a; }
            if (t.op == OpTypeMatrix) { in.locations = t.b; comps = s.T(t.a).b; scalar = s.T(t.a).a; }
            in.locations *= count;
            const SpvType& sc = s.T(scalar);
            in.integer = sc.op == OpTypeInt;
            static const VkFormat ff[4] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
            static const VkFormat fi[4] = {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT};
            static const VkFormat fu[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
            const int ci = static_cast<int>(std::clamp(comps, 1u, 4u)) - 1;
            in.format = !in.integer ? ff[ci] : sc.b ? fi[ci] : fu[ci];
            r.inputs.push_back(in);
            continue;
        }
        if (v.storage != ScUniformConstant && v.storage != ScUniform && v.storage != ScStorageBuffer) continue;
        const uint32_t binding = s.Deco(v.id, DecBinding);
        if (binding == ~0u) continue;
        StageReflection::Res res{};
        res.binding = binding;
        res.count   = count;
        res.name    = s.Name(v.id);
        res.written = written.count(v.id) != 0;
        if (t.op == OpTypeSampledImage || (t.op == OpTypeImage && t.imgSampled == 1)) {
            const SpvType& img = t.op == OpTypeSampledImage ? s.T(t.a) : t;
            res.kind     = ResKind::Sampler;
            res.viewType = ViewTypeOf(img);
            res.shadow   = img.imgDepth == 1;
        } else if (t.op == OpTypeImage) {
            res.kind        = ResKind::Image;
            res.viewType    = ViewTypeOf(t);
            res.imageFormat = StorageFormat(t.imgFormat);
        } else if (t.op == OpTypeStruct) {
            const std::string typeName = s.Name(tid);
            const bool ssbo = v.storage == ScStorageBuffer || s.Deco(tid, DecBufferBlock) != ~0u;
            res.blockType   = tid;
            if (typeName == "gl_DefaultUniformBlock") {
                res.kind           = ResKind::DefaultBlock;
                r.defaultBlockSize = BlockSize(s, tid);
                Flatten(s, tid, 0, "", 0, 16, r.leaves);
            } else {
                res.kind = ssbo ? ResKind::Ssbo : ResKind::Ubo;
            }
            res.name = typeName;
        } else {
            continue;
        }
        r.resources.push_back(res);
    }
    return r;
}

// --- glslang -------------------------------------------------------------------------------------

EShLanguage StageOf(GLenum type) {
    switch (type) {
        case GL_VERTEX_SHADER: return EShLangVertex;
        case GL_FRAGMENT_SHADER: return EShLangFragment;
        case GL_COMPUTE_SHADER: return EShLangCompute;
        case GL_GEOMETRY_SHADER: return EShLangGeometry;
        default: return EShLangCount;
    }
}

VkShaderStageFlagBits VkStageOf(EShLanguage stage) {
    return stage == EShLangVertex ? VK_SHADER_STAGE_VERTEX_BIT : stage == EShLangFragment ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_COMPUTE_BIT;
}

constexpr EShMessages kMessages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);

void Configure(glslang::TShader& sh, EShLanguage stage, const char* const* src) {
    sh.setStrings(src, 1);
    sh.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
    sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
    sh.setEnvInputVulkanRulesRelaxed();
    sh.setAutoMapBindings(true);
    sh.setAutoMapLocations(true);
    sh.setShiftBinding(glslang::EResSampler, kShiftTexture);
    sh.setShiftBinding(glslang::EResTexture, kShiftTexture);
    sh.setShiftBinding(glslang::EResCombinedSampler, kShiftTexture);
    sh.setShiftBinding(glslang::EResImage, kShiftImage);
    sh.setShiftBinding(glslang::EResUbo, kShiftUbo);
    sh.setShiftBinding(glslang::EResSsbo, kShiftSsbo);
}

bool g_glslangReady = false;

std::string StripIndex(const std::string& n) {
    const size_t b = n.find('[');
    return b == std::string::npos ? n : n.substr(0, b);
}

// --- SPIR-V cache ----------------------------------------------------------------------------------
// glslang takes most of a program's creation (the first gameplay frame made about 31 programs in 5
// s). Its output is kept in the engine's DiskCache, keyed by everything that shapes it: this
// version (bump it when Configure or the payload changes), glslang's version, each stage and its
// source. Kinds: "vkspirv" (a linked program's SPIR-V and the bindings its source declares),
// "vkglsl" (a shader source that parses, so glCompileShader can skip the syntax check).
// 2: storage blocks' binding points kept under "ssbo:" (version 1 had them under "ubo:").
// 3: the stages' inputs and outputs matched by name (GetGlslIoMapper), not by declaration order.
// 4: 48 texture units, the image, uniform and storage bindings shifted past them.
// 5: a number of its own for each sampler and picture (NumberApart).
constexpr uint32_t kSpirvCacheVersion = 5;
constexpr uint32_t kGlslangVersion = GLSLANG_VERSION_MAJOR * 10000 + GLSLANG_VERSION_MINOR * 100 + GLSLANG_VERSION_PATCH;

struct ShaderStats {
    int    programs = 0, programsCached = 0, checks = 0, checksCached = 0;
    double glslangMs = 0.0, driverMs = 0.0;
} g_shaderStats;

double MsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

uint64_t CheckKey(EShLanguage stage, const std::string& source) {
    return se::Hasher().Str("vkglsl").Pod(kSpirvCacheVersion).Pod(kGlslangVersion).Pod(static_cast<int32_t>(stage)).Str(source).Value();
}

uint64_t ProgramKey(const std::vector<EShLanguage>& stages, const std::vector<std::string>& sources) {
    se::Hasher h;
    h.Str("vkspirv").Pod(kSpirvCacheVersion).Pod(kGlslangVersion);
    for (size_t i = 0; i < stages.size(); ++i) h.Pod(static_cast<int32_t>(stages[i])).Str(sources[i]);
    return h.Value();
}

using SpirvByStage = std::map<EShLanguage, std::vector<uint32_t>>;
using Declared     = std::unordered_map<std::string, int>;

bool ReadProgram(uint64_t key, SpirvByStage& spirv, Declared& declared) {
    se::CacheBlob blob = se::DiskCache::Open("vkspirv", kSpirvCacheVersion, key);
    if (!blob) return false;
    se::BlobReader r(blob.Data(), blob.Size());
    uint32_t       n = 0;
    r.Pod(n);
    for (uint32_t i = 0; i < n && r.Ok(); ++i) {
        int32_t               st = 0;
        std::vector<uint32_t> words;
        r.Pod(st);
        r.Vec(words);
        spirv[static_cast<EShLanguage>(st)] = std::move(words);
    }
    r.Pod(n);
    for (uint32_t i = 0; i < n && r.Ok(); ++i) {
        std::string name;
        int32_t     binding = 0;
        r.Str(name);
        r.Pod(binding);
        declared[name] = binding;
    }
    if (r.AtEnd()) return true;
    spirv.clear();
    declared.clear();
    return false;
}

void WriteProgram(uint64_t key, const SpirvByStage& spirv, const Declared& declared) {
    se::BlobWriter w;
    w.Pod(static_cast<uint32_t>(spirv.size()));
    for (const auto& [st, words] : spirv) {
        w.Pod(static_cast<int32_t>(st));
        w.Vec(words);
    }
    w.Pod(static_cast<uint32_t>(declared.size()));
    for (const auto& [name, binding] : declared) {
        w.Str(name);
        w.Pod(static_cast<int32_t>(binding));
    }
    se::DiskCache::Write("vkspirv", kSpirvCacheVersion, key, w.bytes.data(), w.bytes.size());
}

// glslang: the program's SPIR-V per stage and the bindings its source declares. False with p.log set.
bool CompileWithGlslang(Program& p, const std::vector<EShLanguage>& stages, const std::vector<std::string>& sources,
                        SpirvByStage& spirv, Declared& declared) {
    std::vector<std::unique_ptr<glslang::TShader>> shaders;
    glslang::TProgram                               prog;
    for (size_t i = 0; i < stages.size(); ++i) {
        auto        sh  = std::make_unique<glslang::TShader>(stages[i]);
        const char* src = sources[i].c_str();
        Configure(*sh, stages[i], &src);
        if (!sh->parse(GetDefaultResources(), 450, false, kMessages)) {
            p.log = sh->getInfoLog();
            return false;
        }
        prog.addShader(sh.get());
        shaders.push_back(std::move(sh));
    }
    if (shaders.empty() || !prog.link(kMessages)) {
        p.log = shaders.empty() ? "no shaders attached" : prog.getInfoLog();
        return false;
    }
    // The bindings as written in the source (before the IO mapper moves them): GL's units and
    // binding points. Resources without one start at 0, as in GL. (Storage blocks listed apart:
    // by default glslang lists them with the uniform blocks, and each then read slot 0.)
    if (prog.buildReflection(EShReflectionDefault | EShReflectionSeparateBuffers)) {
        for (int i = 0; i < prog.getNumUniformVariables(); ++i) {
            const auto& u = prog.getUniform(i);
            if (u.getBinding() >= 0) declared[StripIndex(u.name)] = u.getBinding();
        }
        // Every block is kept, 0 where the source names no binding point: a block missing here is
        // one the lookup below cannot place.
        for (int i = 0; i < prog.getNumUniformBlocks(); ++i) {
            const auto& u = prog.getUniformBlock(i);
            declared["ubo:" + StripIndex(u.name)] = std::max(u.getBinding(), 0);
        }
        for (int i = 0; i < prog.getNumBufferBlocks(); ++i) {
            const auto& u = prog.getBufferBlock(i);
            declared["ssbo:" + StripIndex(u.name)] = std::max(u.getBinding(), 0);
        }
    }
    // The stages' inputs and outputs matched by name, as GL matches them. (glslang's default
    // mapper numbers each stage's in the order they are declared: a fragment shader that declared
    // its inputs in another order than the vertex shader's outputs read the wrong ones, model.frag's
    // v_Atlas2 the vertex shader's v_LodFade.)
    // (The GLSL mapper needs its resolver given: glslang's own Vulkan-relaxed tests take the first
    // stage's.)
    std::unique_ptr<glslang::TIoMapper>      mapper(glslang::GetGlslIoMapper());
    std::unique_ptr<glslang::TIoMapResolver> resolver;
    for (int st = 0; st < EShLangCount && !resolver; ++st) resolver.reset(prog.getGlslIoResolver(static_cast<EShLanguage>(st)));
    if (!resolver || !prog.mapIO(resolver.get(), mapper.get())) {
        p.log = std::string("binding assignment failed: ") + prog.getInfoLog();
        return false;
    }
    for (EShLanguage st : stages) {
        glslang::SpvOptions opt;
        opt.disableOptimizer = false;
        opt.validate         = false;
        glslang::GlslangToSpv(*prog.getIntermediate(st), spirv[st], &opt);
    }
    std::vector<std::vector<uint32_t>*> words;
    for (auto& [st, w] : spirv) words.push_back(&w);
    if (!NumberApart(words)) p.log = "more samplers or pictures than binding numbers";
    return p.log.empty();
}

}  // namespace

void PrintShaderStats() {
    const ShaderStats& s = g_shaderStats;
    if (s.programs == 0 && s.checks == 0) return;
    std::printf("## vk shaders: %d programs (%d from cache), %d sources checked (%d from cache), glslang %.0f ms, driver %.0f ms\n",
                s.programs, s.programsCached, s.checks, s.checksCached, s.glslangMs, s.driverMs);
    std::fflush(stdout);
}

// SE_VK_SHADER_STATS=1: what the driver made of each program used, from a pipeline built only to be
// asked (VK_KHR_pipeline_executable_properties), stage by stage, with how many draws or dispatches
// a frame it had: most used first.
namespace {
std::vector<std::pair<uint64_t, std::string>> g_programStats;  // (uses, line) of the programs measured so far
}  // namespace

// One program's statistics, kept for the list printed at the end: when it is deleted (the renderer
// deletes most before the backend shuts down) or at the end.
void MeasureProgram(GLuint name, Program& p) {
    if (!g || !g->shaderStats || !g->GetPipelineExecutablePropertiesKHR || !g->GetPipelineExecutableStatisticsKHR) return;
    if (!p.linked || p.spirvKept.empty() || p.measured) return;  // (unused ones too: SE_SHADER_PROBE's variants)
    p.measured = true;
    const double frames = std::max(1.0, static_cast<double>(g->frameSerial));
    {
        std::vector<VkShaderModule>                  modules;
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        for (const auto& [st, code] : p.spirvKept) {
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize      = code.size() * 4;
            mi.pCode         = code.data();
            VkShaderModule m = VK_NULL_HANDLE;
            if (vkCreateShaderModule(g->dev, &mi, nullptr, &m) != VK_SUCCESS) continue;
            modules.push_back(m);
            VkPipelineShaderStageCreateInfo si{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            si.stage  = VkStageOf(static_cast<EShLanguage>(st));
            si.module = m;
            si.pName  = "main";
            stages.push_back(si);
        }
        VkPipeline pipe = VK_NULL_HANDLE;
        if (p.compute && stages.size() == 1) {
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.flags  = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
            ci.stage  = stages[0];
            ci.layout = p.layout;
            vkCreateComputePipelines(g->dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
        } else if (!p.compute && !stages.empty()) {
            std::vector<VkVertexInputBindingDescription>   binds;
            std::vector<VkVertexInputAttributeDescription> attrs;
            for (const VertexInput& in : p.inputs)
                for (uint32_t k = 0; k < in.locations; ++k) {
                    const uint32_t b = static_cast<uint32_t>(binds.size());
                    binds.push_back({b, 16, VK_VERTEX_INPUT_RATE_VERTEX});
                    attrs.push_back({in.location + k, b, in.format, 0});
                }
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount   = static_cast<uint32_t>(binds.size());
            vi.pVertexBindingDescriptions      = binds.data();
            vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
            vi.pVertexAttributeDescriptions    = attrs.data();
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.lineWidth   = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
            ds.depthCompareOp  = VK_COMPARE_OP_LESS;
            VkPipelineColorBlendAttachmentState att[kMaxDrawBuffers]{};
            VkFormat                            colours[kMaxDrawBuffers];
            for (int i = 0; i < kMaxDrawBuffers; ++i) att[i].colorWriteMask = 0xF, colours[i] = VK_FORMAT_R16G16B16A16_SFLOAT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = kMaxDrawBuffers;
            cb.pAttachments    = att;
            const VkDynamicState             dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dy.dynamicStateCount = 2;
            dy.pDynamicStates    = dyn;
            VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            ri.colorAttachmentCount    = kMaxDrawBuffers;
            ri.pColorAttachmentFormats = colours;
            ri.depthAttachmentFormat   = VK_FORMAT_D32_SFLOAT;
            VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gi.pNext               = &ri;
            gi.flags               = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
            gi.stageCount          = static_cast<uint32_t>(stages.size());
            gi.pStages             = stages.data();
            gi.pVertexInputState   = &vi;
            gi.pInputAssemblyState = &ia;
            gi.pViewportState      = &vp;
            gi.pRasterizationState = &rs;
            gi.pMultisampleState   = &ms;
            gi.pDepthStencilState  = &ds;
            gi.pColorBlendState    = &cb;
            gi.pDynamicState       = &dy;
            gi.layout              = p.layout;
            vkCreateGraphicsPipelines(g->dev, VK_NULL_HANDLE, 1, &gi, nullptr, &pipe);
        }
        const std::string label = p.label.empty() ? "program " + std::to_string(name) : p.label;
        std::string       line;
        if (pipe) {
            VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
            pi.pipeline    = pipe;
            uint32_t count = 0;
            g->GetPipelineExecutablePropertiesKHR(g->dev, &pi, &count, nullptr);
            std::vector<VkPipelineExecutablePropertiesKHR> props(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
            g->GetPipelineExecutablePropertiesKHR(g->dev, &pi, &count, props.data());
            for (uint32_t e = 0; e < count; ++e) {
                VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
                ei.pipeline        = pipe;
                ei.executableIndex = e;
                uint32_t sc        = 0;
                g->GetPipelineExecutableStatisticsKHR(g->dev, &ei, &sc, nullptr);
                std::vector<VkPipelineExecutableStatisticKHR> stats(sc, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
                g->GetPipelineExecutableStatisticsKHR(g->dev, &ei, &sc, stats.data());
                line += std::string(" | ") + props[e].name + ":";
                for (const VkPipelineExecutableStatisticKHR& s : stats) {
                    char v[48];
                    switch (s.format) {
                        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: std::snprintf(v, sizeof v, "%s", s.value.b32 ? "yes" : "no"); break;
                        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: std::snprintf(v, sizeof v, "%lld", static_cast<long long>(s.value.i64)); break;
                        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: std::snprintf(v, sizeof v, "%llu", static_cast<unsigned long long>(s.value.u64)); break;
                        default: std::snprintf(v, sizeof v, "%.2f", s.value.f64); break;
                    }
                    line += std::string(" ") + s.name + "=" + v + ",";
                }
            }
            vkDestroyPipeline(g->dev, pipe, nullptr);
        } else {
            line = " | no pipeline could be made";
        }
        for (VkShaderModule m : modules) vkDestroyShaderModule(g->dev, m, nullptr);
        char head[256];
        std::snprintf(head, sizeof head, "## vk shader stats %s (%.1f a frame)", label.c_str(), static_cast<double>(p.uses) / frames);
        g_programStats.push_back({p.uses, head + line});
    }
}

void PrintProgramStatistics() {
    if (!g || !g->shaderStats) return;
    for (auto& [n, p] : g->programs) MeasureProgram(n, *p);
    std::sort(g_programStats.begin(), g_programStats.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [uses, line] : g_programStats) std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

void CompileShader(ShaderObj& s) {
    if (!g_glslangReady) g_glslangReady = glslang::InitializeProcess();
    const EShLanguage stage = StageOf(s.type);
    s.log.clear();
    if (stage == EShLangCount || stage == EShLangGeometry) {
        s.compiled = false;
        s.log      = "shader stage not supported by the Vulkan backend";
        return;
    }
    // A syntax check here, so that glGetShaderiv reports errors where GL would; linking compiles
    // again. A source that parsed once is remembered on disk.
    SE_LOAD_SCOPE("vk: shader syntax check");
    ++g_shaderStats.checks;
    const uint64_t key = CheckKey(stage, s.source);
    if (se::DiskCache::Open("vkglsl", kSpirvCacheVersion, key)) {
        ++g_shaderStats.checksCached;
        s.compiled = true;
        return;
    }
    const auto       t0 = std::chrono::steady_clock::now();
    glslang::TShader sh(stage);
    const char*      src = s.source.c_str();
    Configure(sh, stage, &src);
    s.compiled = sh.parse(GetDefaultResources(), 450, false, kMessages);
    g_shaderStats.glslangMs += MsSince(t0);
    if (!s.compiled) {
        s.log = sh.getInfoLog();
        return;
    }
    const uint8_t ok = 1;
    se::DiskCache::Write("vkglsl", kSpirvCacheVersion, key, &ok, 1);
}

void DestroyProgram(Program& p) {
    ++g->programEpoch;
    if (p.counting) {
        DestroyProgram(*p.counting);
        if (g->boundGraphics == p.counting.get()) g->boundGraphics = nullptr;
        p.counting.reset();
    }
    VkShaderEXT           shaders[3] = {p.vs, p.fs, p.cs};
    VkDescriptorSetLayout sl         = p.setLayout;
    VkPipelineLayout      pl         = p.layout;
    DeferDelete([shaders, sl, pl]() {
        for (VkShaderEXT s : shaders)
            if (s) g->DestroyShaderEXT(g->dev, s, nullptr);
        if (pl) vkDestroyPipelineLayout(g->dev, pl, nullptr);
        if (sl) vkDestroyDescriptorSetLayout(g->dev, sl, nullptr);
    });
    p.vs = p.fs = p.cs = VK_NULL_HANDLE;
    p.setLayout        = VK_NULL_HANDLE;
    p.layout           = VK_NULL_HANDLE;
    p.linked           = false;
}

void LinkProgram(Program& p) {
    std::vector<std::string> sources;
    std::vector<GLenum>      types;
    for (GLuint n : p.shaders) {
        auto it = g->shaderObjs.find(n);
        if (it == g->shaderObjs.end()) continue;
        types.push_back(it->second->type);
        sources.push_back(it->second->source);
    }
    LinkSources(p, types, sources);
    if (!p.linked || p.compute || !g->interlock) return;
    for (size_t i = 0; i < types.size(); ++i) (types[i] == GL_VERTEX_SHADER ? p.vertexSource : p.fragmentSource) = std::move(sources[i]);
}

void LinkSources(Program& p, const std::vector<GLenum>& types, const std::vector<std::string>& sources) {
    ++g->programEpoch;
    if (!g_glslangReady) g_glslangReady = glslang::InitializeProcess();
    if (p.linked || p.vs || p.cs) DestroyProgram(p);
    p.log.clear();
    p.resources.clear();
    p.leaves.clear();
    p.locations.clear();
    p.inputs.clear();
    p.attribLocations.clear();
    p.defaultBlock = -1;
    p.compute      = false;

    SE_LOAD_SCOPE("vk: program link");
    std::vector<EShLanguage> stages;
    for (GLenum type : types) stages.push_back(StageOf(type));
    for (EShLanguage st : stages) {
        if (st == EShLangCount || st == EShLangGeometry) {
            p.log = "shader stage not supported by the Vulkan backend";
            return;
        }
        if (st == EShLangCompute) p.compute = true;
    }
    if (stages.empty()) {
        p.log = "no shaders attached";
        return;
    }
    ++g_shaderStats.programs;
    SpirvByStage   spirv;
    Declared       declared;
    const uint64_t cacheKey = ProgramKey(stages, sources);
    if (ReadProgram(cacheKey, spirv, declared)) {
        ++g_shaderStats.programsCached;
    } else {
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = CompileWithGlslang(p, stages, sources, spirv, declared);
        g_shaderStats.glslangMs += MsSince(t0);
        if (!ok) return;
        WriteProgram(cacheKey, spirv, declared);
    }
    for (const auto& [st, words] : spirv) se::DiskCache::Tally(words.data(), words.size() * 4);

    // Resources of all stages by binding.
    std::map<uint32_t, Resource> byBinding;
    uint32_t                     blockSize = 0;
    for (auto& [st, words] : spirv) {
        const VkShaderStageFlagBits stage = VkStageOf(st);
        StageReflection r = Reflect(words, st == EShLangVertex);
        if (st == EShLangVertex) p.inputs = r.inputs;
        if (st == EShLangFragment) NoteFragment(p, words);
        if (r.defaultBlockSize > blockSize) {
            blockSize = r.defaultBlockSize;
            p.leaves  = r.leaves;
        }
        for (auto& res : r.resources) {
            Resource& o = byBinding[res.binding];
            o.kind      = res.kind;
            o.binding   = res.binding;
            o.count     = std::max(o.count, res.count);
            o.viewType  = res.viewType;
            o.shadow    = res.shadow;
            o.imageFormat = res.imageFormat;
            o.name      = res.name;
            o.stages |= stage;
            if (res.written && (res.kind == ResKind::Image || res.kind == ResKind::Ssbo)) o.writtenIn |= stage;
        }
    }
    for (auto& [b, res] : byBinding) {
        switch (res.kind) {
            case ResKind::Sampler: res.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; break;
            case ResKind::Image: res.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; break;
            case ResKind::Ssbo: res.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; break;
            default: res.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; break;
        }
        std::string key = res.name;
        if (res.kind == ResKind::Ubo) key = "ubo:" + res.name;
        if (res.kind == ResKind::Ssbo) key = "ssbo:" + res.name;
        auto it = declared.find(key);
        const int base = it == declared.end() ? 0 : it->second;
        if (it == declared.end() && (res.kind == ResKind::Ubo || res.kind == ResKind::Ssbo))
            SE_LOG_ERROR("[vkgl] block {} has no binding point from the source: it reads binding point 0", key);
        res.slot.resize(res.count);
        for (uint32_t i = 0; i < res.count; ++i) res.slot[i] = base + static_cast<int>(i);
        if (res.kind == ResKind::DefaultBlock) p.defaultBlock = static_cast<int>(p.resources.size());
        p.resources.push_back(res);
    }
    p.uniforms.assign(blockSize, 0);
    p.uniformsDirty = true;
    p.uploadedFrame = ~0ull;

    // GL locations: one per leaf element, plus every sampler and image uniform.
    for (size_t i = 0; i < p.leaves.size(); ++i) {
        const UniformLeaf& l = p.leaves[i];
        const GLint        base = static_cast<GLint>(i) << 12;
        p.locations[l.name]     = base;
        if (l.arraySize)
            for (uint32_t e = 0; e < l.arraySize; ++e) p.locations[l.name + "[" + std::to_string(e) + "]"] = base + static_cast<GLint>(e);
    }
    for (size_t r = 0; r < p.resources.size(); ++r) {
        const Resource& res = p.resources[r];
        if (res.kind != ResKind::Sampler && res.kind != ResKind::Image) continue;
        UniformLeaf l;
        l.name      = res.name;
        l.resource  = static_cast<int>(r);
        l.arraySize = res.count > 1 ? res.count : 0;
        p.leaves.push_back(l);
        const GLint base    = static_cast<GLint>(p.leaves.size() - 1) << 12;
        p.locations[l.name] = base;
        if (res.count > 1)
            for (uint32_t e = 0; e < res.count; ++e) p.locations[l.name + "[" + std::to_string(e) + "]"] = base + static_cast<GLint>(e);
    }
    for (const auto& in : p.inputs) p.attribLocations[in.name] = static_cast<GLint>(in.location);

    // Vulkan objects.
    std::vector<VkDescriptorSetLayoutBinding> lb;
    for (const auto& res : p.resources) {
        VkDescriptorSetLayoutBinding b{};
        b.binding         = res.binding;
        b.descriptorType  = res.type;
        b.descriptorCount = res.count;
        b.stageFlags      = VK_SHADER_STAGE_ALL;
        lb.push_back(b);
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = static_cast<uint32_t>(lb.size());
    li.pBindings    = lb.data();
    if (vkCreateDescriptorSetLayout(g->dev, &li, nullptr, &p.setLayout) != VK_SUCCESS) {
        p.log = "descriptor set layout failed";
        return;
    }
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts    = &p.setLayout;
    vkCreatePipelineLayout(g->dev, &pli, nullptr, &p.layout);

    std::vector<VkShaderCreateInfoEXT> infos;
    std::vector<EShLanguage>           order;
    for (EShLanguage st : {EShLangVertex, EShLangFragment, EShLangCompute}) {
        auto it = spirv.find(st);
        if (it == spirv.end()) continue;
        VkShaderCreateInfoEXT ci{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT};
        ci.stage    = VkStageOf(st);
        ci.nextStage = st == EShLangVertex && spirv.count(EShLangFragment) ? VK_SHADER_STAGE_FRAGMENT_BIT : 0;
        ci.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        ci.codeSize = it->second.size() * 4;
        ci.pCode    = it->second.data();
        ci.pName    = "main";
        ci.setLayoutCount = 1;
        ci.pSetLayouts    = &p.setLayout;
        infos.push_back(ci);
        order.push_back(st);
    }
    if (infos.size() > 1)
        for (auto& ci : infos) ci.flags |= VK_SHADER_CREATE_LINK_STAGE_BIT_EXT;
    std::vector<VkShaderEXT> made(infos.size());
    const auto     t1 = std::chrono::steady_clock::now();
    const VkResult r = g->CreateShadersEXT(g->dev, static_cast<uint32_t>(infos.size()), infos.data(), nullptr, made.data());
    g_shaderStats.driverMs += MsSince(t1);
    if (r != VK_SUCCESS) {
        p.log = "vkCreateShadersEXT failed: " + std::to_string(static_cast<int>(r));
        for (VkShaderEXT s : made)
            if (s) g->DestroyShaderEXT(g->dev, s, nullptr);
        return;
    }
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] == EShLangVertex) p.vs = made[i];
        else if (order[i] == EShLangFragment) p.fs = made[i];
        else p.cs = made[i];
    }
    if (!p.compute && (!p.vs || !p.fs)) {
        p.log = "a program needs a vertex and a fragment shader";
        return;
    }
    p.linked = true;
    if (g->shaderStats)
        for (const auto& [st, code] : spirv) p.spirvKept.push_back({static_cast<int>(st), code});
}

GLint UniformLocation(Program& p, const char* name) {
    auto it = p.locations.find(name);
    return it == p.locations.end() ? -1 : it->second;
}

void SetUniform(Program& p, GLint location, int components, int count, const float* f, const GLint* iv, bool matrix) {
    if (location < 0) return;
    const size_t leafIndex = static_cast<size_t>(location) >> 12;
    uint32_t     element   = static_cast<uint32_t>(location) & 0xFFF;
    if (leafIndex >= p.leaves.size()) return;
    const UniformLeaf& l = p.leaves[leafIndex];
    if (l.resource >= 0) {  // a sampler or image: its unit
        Resource& res = p.resources[l.resource];
        for (int k = 0; k < count && element + k < res.slot.size(); ++k)
            res.slot[element + k] = iv ? iv[k] : static_cast<int>(f[k]);
        return;
    }
    const uint32_t elements = l.arraySize ? l.arraySize : 1;
    uint8_t*       base     = p.uniforms.data();
    for (int k = 0; k < count && element < elements; ++k, ++element) {
        uint8_t* dst = base + l.offset + element * l.arrayStride;
        if (matrix) {
            const int rows = static_cast<int>(l.rows), cols = static_cast<int>(l.columns);
            const float* m = f + k * components;
            for (int c = 0; c < cols; ++c) {
                const int src = c * (components == 16 ? 4 : components == 9 ? 3 : rows);
                if (dst + c * l.matrixStride + rows * 4 <= base + p.uniforms.size())
                    std::memcpy(dst + c * l.matrixStride, m + src, rows * 4);
            }
            continue;
        }
        const int n = std::min<int>(components, static_cast<int>(l.rows));
        if (dst + n * 4 > base + p.uniforms.size()) break;
        for (int c = 0; c < n; ++c) {
            if (l.scalar == 0) {
                const float v = f ? f[k * components + c] : static_cast<float>(iv[k * components + c]);
                std::memcpy(dst + 4 * c, &v, 4);
            } else {
                int32_t v = iv ? iv[k * components + c] : static_cast<int32_t>(f[k * components + c]);
                if (l.scalar == 3) v = v != 0 ? 1 : 0;
                std::memcpy(dst + 4 * c, &v, 4);
            }
        }
    }
    p.uniformsDirty = true;
}

}  // namespace se::vkgl
#endif
