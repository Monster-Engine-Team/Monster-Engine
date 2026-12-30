// The binding numbers glslang gives a program's samplers and storage pictures, made one each.
#if SE_HAS_VULKAN
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "VkGlCore.h"

namespace se::vkgl {

namespace {

constexpr uint32_t kOpName = 5, kOpFunction = 54, kOpVariable = 59, kOpDecorate = 71;
constexpr uint32_t kDecBinding = 33, kUniformConstant = 0;

struct Opaque {
    std::string name;
    uint32_t*   number = nullptr;  // in its stage's words
};

// The samplers and pictures a stage's functions touch.
std::vector<Opaque> UsedIn(std::vector<uint32_t>& words) {
    std::unordered_map<uint32_t, std::string> names;
    std::unordered_map<uint32_t, uint32_t*>   numbers;
    std::unordered_set<uint32_t>              used;
    std::vector<uint32_t>                     held;
    bool                                      inFunction = false;
    for (size_t i = 5; i < words.size();) {
        const uint32_t op = words[i] & 0xFFFF, n = words[i] >> 16;
        if (n == 0 || i + n > words.size()) break;
        uint32_t* o = words.data() + i + 1;
        inFunction |= op == kOpFunction;
        if (inFunction) used.insert(o, o + n - 1);
        else if (op == kOpName) names[o[0]] = reinterpret_cast<const char*>(o + 1);
        else if (op == kOpDecorate && o[1] == kDecBinding) numbers[o[0]] = o + 2;
        else if (op == kOpVariable && o[2] == kUniformConstant) held.push_back(o[1]);
        i += n;
    }
    std::vector<Opaque> out;
    for (uint32_t id : held)
        if (used.count(id) && numbers.count(id)) out.push_back({names[id], numbers[id]});
    return out;
}

}  // namespace

// glslang's mapper gives a sampler of one stage the number of another stage's when the first is also declared, unused, in the
// second: the vertex shader's waves were then read from the fragment shader's shadow map.
bool NumberApart(const std::vector<std::vector<uint32_t>*>& stages) {
    std::vector<Opaque> all;
    for (std::vector<uint32_t>* words : stages)
        for (Opaque& o : UsedIn(*words)) all.push_back(std::move(o));
    std::unordered_set<uint32_t>    taken;
    std::map<std::string, uint32_t> given;
    std::map<uint32_t, std::string> owner;
    for (const Opaque& o : all) taken.insert(*o.number);
    for (Opaque& o : all) {
        auto [it, first] = given.try_emplace(o.name, *o.number);
        if (first && !owner.try_emplace(*o.number, o.name).second) {
            const uint32_t end = *o.number < kShiftImage ? kShiftImage : kShiftUbo;
            uint32_t       n   = end == kShiftImage ? kShiftTexture : kShiftImage;
            while (n < end && taken.count(n)) ++n;
            if (n == end) return false;
            taken.insert(n);
            owner[n] = o.name, it->second = n;
        }
        *o.number = it->second;
    }
    return true;
}

}  // namespace se::vkgl
#endif
