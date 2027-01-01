#include "Gpu.h"

#include "engine/lightbake/Parallel.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace se::bake::gpu {
namespace {

void Must(VkResult result, const char* what) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string("Vulkan: ") + what + " gave " + std::to_string(static_cast<int>(result)));
}

VKAPI_ATTR VkBool32 VKAPI_CALL Complain(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                        const VkDebugUtilsMessengerCallbackDataEXT* data, void* count) {
    if (++*static_cast<int*>(count) <= 10) std::printf("  Vulkan: %s\n", data->pMessage);
    return VK_FALSE;
}

constexpr uint64_t kStaging = 32ull << 20;

// One core copies slower than the card takes it.
void Copy(void* to, const void* from, uint64_t bytes) {
    constexpr uint64_t kPart = 2ull << 20;
    Parallel((bytes + kPart - 1) / kPart, [&](size_t i) { std::memcpy(static_cast<char*>(to) + i * kPart, static_cast<const char*>(from) + i * kPart, std::min(kPart, bytes - i * kPart)); }, 1);
}

}  // namespace

struct Gpu::Data {
    VkInstance               instance  = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice         card      = VK_NULL_HANDLE;
    VkDevice                 device    = VK_NULL_HANDLE;
    VkQueue                  queue     = VK_NULL_HANDLE;
    VkCommandPool            pool      = VK_NULL_HANDLE;
    VkCommandBuffer          commands  = VK_NULL_HANDLE;
    VkFence                  fence     = VK_NULL_HANDLE;
    VkQueryPool              clock     = VK_NULL_HANDLE;
    double                   tick      = 0.0;  // seconds
    uint32_t                 family    = 0;

    VkPhysicalDeviceMemoryProperties memory{};
    uint32_t                         scratchAlignment = 256;

    Buffer staging;
    void*  mapped = nullptr;

    std::vector<Buffer>                     buffers;
    std::vector<Program>                    programs;
    std::vector<VkAccelerationStructureKHR> trees;

    PFN_vkCreateAccelerationStructureKHR           createTree;
    PFN_vkDestroyAccelerationStructureKHR          destroyTree;
    PFN_vkGetAccelerationStructureBuildSizesKHR    treeSizes;
    PFN_vkCmdBuildAccelerationStructuresKHR        buildTrees;
    PFN_vkGetAccelerationStructureDeviceAddressKHR treeAddress;

    void Allocate(Buffer& b, VkBufferUsageFlags usage, VkMemoryPropertyFlags wanted) const {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size  = b.bytes;
        info.usage = usage;
        Must(vkCreateBuffer(device, &info, nullptr, &b.buffer), "vkCreateBuffer");
        VkMemoryRequirements needs;
        vkGetBufferMemoryRequirements(device, b.buffer, &needs);
        uint32_t type = 0;
        while (type < memory.memoryTypeCount && !((needs.memoryTypeBits >> type & 1) && (memory.memoryTypes[type].propertyFlags & wanted) == wanted))
            ++type;
        if (type == memory.memoryTypeCount) throw std::runtime_error("Vulkan: no memory of the kind asked for");
        VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
        allocate.allocationSize  = needs.size;
        allocate.memoryTypeIndex = type;
        VkResult result = vkAllocateMemory(device, &allocate, nullptr, &b.memory);
        // Offline scratch can spill into a compatible system heap without changing the solve.
        // A discrete card may have several types backed by the same exhausted local heap.
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && wanted == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            for (uint32_t i = 0; i < memory.memoryTypeCount && result == VK_ERROR_OUT_OF_DEVICE_MEMORY; ++i) {
                const auto& candidate = memory.memoryTypes[i];
                if (!(needs.memoryTypeBits & (1u << i)) ||
                    (memory.memoryHeaps[candidate.heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ||
                    !(candidate.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
                allocate.memoryTypeIndex = i;
                result = vkAllocateMemory(device, &allocate, nullptr, &b.memory);
                if (result == VK_SUCCESS) std::printf("## bake: %.1f MiB of GPU scratch in shared memory\n", double(needs.size) / 1048576.0);
            }
        }
        if (result != VK_SUCCESS) {
            vkDestroyBuffer(device, b.buffer, nullptr);
            b = {};
            Must(result, "vkAllocateMemory");
        }
        result = vkBindBufferMemory(device, b.buffer, b.memory, 0);
        if (result != VK_SUCCESS) {
            vkDestroyBuffer(device, b.buffer, nullptr);
            vkFreeMemory(device, b.memory, nullptr);
            b = {};
            Must(result, "vkBindBufferMemory");
        }
        VkBufferDeviceAddressInfo at{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        at.buffer = b.buffer;
        b.address = vkGetBufferDeviceAddress(device, &at);
    }

    // Everything recorded sees what came before it.
    void Begin() const {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Must(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer");
        Barrier();
    }
    void Barrier() const {
        VkMemoryBarrier2 all{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        all.srcStageMask = all.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
        all.srcAccessMask                   = VK_ACCESS_2_MEMORY_WRITE_BIT;
        all.dstAccessMask                   = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount = 1;
        info.pMemoryBarriers    = &all;
        vkCmdPipelineBarrier2(commands, &info);
    }
};

Gpu::Gpu(bool checked) : data_(std::make_unique<Data>()) {
#ifdef _WIN32
    // The DLL is loaded at the first call, and a PC without a Vulkan driver has none.
    if (!LoadLibraryA("vulkan-1.dll")) throw std::runtime_error("Vulkan: no driver on this PC");
#endif
    Data&             d = *data_;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion         = VK_API_VERSION_1_3;
    const char* layer      = "VK_LAYER_KHRONOS_validation";
    const char* debugUtils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;

    VkDebugUtilsMessengerCreateInfoEXT listen{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    listen.messageSeverity                   = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    listen.messageType                       = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    listen.pfnUserCallback                   = Complain;
    listen.pUserData                         = &complaints_;
    const VkValidationFeatureEnableEXT order = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT            features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, &listen};
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures    = &order;

    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &app;
    if (checked) {
        instance.pNext                   = &features;
        instance.enabledLayerCount       = 1;
        instance.ppEnabledLayerNames     = &layer;
        instance.enabledExtensionCount   = 1;
        instance.ppEnabledExtensionNames = &debugUtils;
    }
    Must(vkCreateInstance(&instance, nullptr, &d.instance), "vkCreateInstance");
    if (checked) {
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(d.instance, "vkCreateDebugUtilsMessengerEXT"));
        Must(create(d.instance, &listen, nullptr, &d.messenger), "vkCreateDebugUtilsMessengerEXT");
    }

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(d.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> cards(count);
    vkEnumeratePhysicalDevices(d.instance, &count, cards.data());
    bool polite = false;
    for (VkPhysicalDevice card : cards) {
        uint32_t extensions = 0;
        vkEnumerateDeviceExtensionProperties(card, nullptr, &extensions, nullptr);
        std::vector<VkExtensionProperties> has(extensions);
        vkEnumerateDeviceExtensionProperties(card, nullptr, &extensions, has.data());
        const auto Has = [&](const char* name) {
            return std::ranges::any_of(has, [&](const auto& e) { return !std::strcmp(e.extensionName, name); });
        };
        if (!Has(VK_KHR_RAY_QUERY_EXTENSION_NAME)) continue;
        d.card = card;
        polite = Has(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);
        break;
    }
    if (!d.card) throw std::runtime_error("Vulkan: no card with ray queries");

    VkPhysicalDeviceAccelerationStructurePropertiesKHR treeProperties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2                        properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &treeProperties};
    vkGetPhysicalDeviceProperties2(d.card, &properties);
    vkGetPhysicalDeviceMemoryProperties(d.card, &d.memory);
    d.tick             = properties.properties.limits.timestampPeriod * 1e-9;
    d.scratchAlignment = treeProperties.minAccelerationStructureScratchOffsetAlignment;

    // A family that only computes leaves the one that draws the desktop alone.
    vkGetPhysicalDeviceQueueFamilyProperties(d.card, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(d.card, &count, families.data());
    int best = -1;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) || !families[i].timestampValidBits) continue;
        if (best < 0 || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) best = static_cast<int>(i);
    }
    if (best < 0) throw std::runtime_error("Vulkan: no queue that computes");
    d.family = static_cast<uint32_t>(best);

    const float                              priority = 0.0f;
    VkDeviceQueueGlobalPriorityCreateInfoKHR low{VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
    low.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, polite ? &low : nullptr};
    queue.queueFamilyIndex = d.family;
    queue.queueCount       = 1;
    queue.pQueuePriorities = &priority;

    VkPhysicalDeviceRayQueryFeaturesKHR rays{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    rays.rayQuery = VK_TRUE;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR trees{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rays};
    trees.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &trees};
    v13.synchronization2 = VK_TRUE;
    v13.maintenance4     = VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    v12.bufferDeviceAddress = VK_TRUE;
    v12.scalarBlockLayout   = VK_TRUE;
    VkPhysicalDeviceFeatures2 wanted{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12};
    wanted.features.shaderInt64 = VK_TRUE;

    std::vector<const char*> names = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                      VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    if (polite) names.push_back(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &wanted};
    device.queueCreateInfoCount    = 1;
    device.pQueueCreateInfos       = &queue;
    device.enabledExtensionCount   = static_cast<uint32_t>(names.size());
    device.ppEnabledExtensionNames = names.data();
    Must(vkCreateDevice(d.card, &device, nullptr, &d.device), "vkCreateDevice");
    vkGetDeviceQueue(d.device, d.family, 0, &d.queue);

    const auto Find = [&](auto& function, const char* name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(vkGetDeviceProcAddr(d.device, name));
    };
    Find(d.createTree, "vkCreateAccelerationStructureKHR");
    Find(d.destroyTree, "vkDestroyAccelerationStructureKHR");
    Find(d.treeSizes, "vkGetAccelerationStructureBuildSizesKHR");
    Find(d.buildTrees, "vkCmdBuildAccelerationStructuresKHR");
    Find(d.treeAddress, "vkGetAccelerationStructureDeviceAddressKHR");

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = d.family;
    Must(vkCreateCommandPool(d.device, &pool, nullptr, &d.pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    commands.commandPool        = d.pool;
    commands.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commands.commandBufferCount = 1;
    Must(vkAllocateCommandBuffers(d.device, &commands, &d.commands), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    Must(vkCreateFence(d.device, &fence, nullptr, &d.fence), "vkCreateFence");
    VkQueryPoolCreateInfo clock{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    clock.queryType  = VK_QUERY_TYPE_TIMESTAMP;
    clock.queryCount = 2;
    Must(vkCreateQueryPool(d.device, &clock, nullptr, &d.clock), "vkCreateQueryPool");

    d.staging.bytes = kStaging;
    d.Allocate(d.staging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    Must(vkMapMemory(d.device, d.staging.memory, 0, kStaging, 0, &d.mapped), "vkMapMemory");
}

Gpu::~Gpu() {
    Data& d = *data_;
    vkDeviceWaitIdle(d.device);
    for (const Program& p : d.programs) {
        vkDestroyPipeline(d.device, p.pipeline, nullptr);
        vkDestroyPipelineLayout(d.device, p.layout, nullptr);
    }
    for (VkAccelerationStructureKHR tree : d.trees) d.destroyTree(d.device, tree, nullptr);
    while (!d.buffers.empty()) {
        Buffer b = d.buffers.back();
        Free(b);
    }
    vkDestroyBuffer(d.device, d.staging.buffer, nullptr);
    vkFreeMemory(d.device, d.staging.memory, nullptr);
    vkDestroyQueryPool(d.device, d.clock, nullptr);
    vkDestroyFence(d.device, d.fence, nullptr);
    vkDestroyCommandPool(d.device, d.pool, nullptr);
    vkDestroyDevice(d.device, nullptr);
    if (d.messenger) {
        const auto destroy =
            reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(d.instance, "vkDestroyDebugUtilsMessengerEXT"));
        destroy(d.instance, d.messenger, nullptr);
    }
    vkDestroyInstance(d.instance, nullptr);
}

void Gpu::Submit() {
    Data& d = *data_;
    Must(vkEndCommandBuffer(d.commands), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    commands.commandBuffer = d.commands;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos    = &commands;
    Must(vkQueueSubmit2(d.queue, 1, &submit, d.fence), "vkQueueSubmit2");
    Must(vkWaitForFences(d.device, 1, &d.fence, VK_TRUE, 30'000'000'000ull), "waiting for the card");
    Must(vkResetFences(d.device, 1, &d.fence), "vkResetFences");
}

Gpu::Buffer Gpu::Make(uint64_t bytes) {
    Buffer b;
    b.bytes = std::max<uint64_t>(bytes, 16);
    data_->Allocate(b,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    data_->buffers.push_back(b);
    return b;
}

void Gpu::Free(Buffer& buffer) {
    Data& d = *data_;
    if (!buffer.buffer) return;
    std::erase_if(d.buffers, [&](const Buffer& b) { return b.buffer == buffer.buffer; });
    vkDestroyBuffer(d.device, buffer.buffer, nullptr);
    vkFreeMemory(d.device, buffer.memory, nullptr);
    buffer = {};
}

void Gpu::Write(const Buffer& to, const void* from, uint64_t bytes) {
    Data& d = *data_;
    for (uint64_t at = 0; at < bytes; at += kStaging) {
        const uint64_t part = std::min(kStaging, bytes - at);
        Copy(d.mapped, static_cast<const char*>(from) + at, part);
        d.Begin();
        const VkBufferCopy copy{0, at, part};
        vkCmdCopyBuffer(d.commands, d.staging.buffer, to.buffer, 1, &copy);
        Submit();
    }
}

void Gpu::Read(const Buffer& from, void* to, uint64_t bytes) {
    Data& d = *data_;
    for (uint64_t at = 0; at < bytes; at += kStaging) {
        const uint64_t part = std::min(kStaging, bytes - at);
        d.Begin();
        const VkBufferCopy copy{at, 0, part};
        vkCmdCopyBuffer(d.commands, from.buffer, d.staging.buffer, 1, &copy);
        d.Barrier();
        Submit();
        Copy(static_cast<char*>(to) + at, d.mapped, part);
    }
}

void Gpu::Clear(const Buffer& buffer, uint64_t bytes) {
    data_->Begin();
    vkCmdFillBuffer(data_->commands, buffer.buffer, 0, bytes, 0);
    Submit();
}

uint64_t Gpu::Tree(const Triangles& t) {
    Data& d = *data_;

    const auto Build = [&](VkAccelerationStructureTypeKHR type, std::span<const VkAccelerationStructureGeometryKHR> geometry,
                           std::span<const uint32_t> counts, std::span<const VkAccelerationStructureBuildRangeInfoKHR> ranges) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type          = type;
        info.flags         = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        info.mode          = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = static_cast<uint32_t>(geometry.size());
        info.pGeometries   = geometry.data();
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        d.treeSizes(d.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts.data(), &sizes);

        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.buffer = Make(sizes.accelerationStructureSize).buffer;
        create.size   = sizes.accelerationStructureSize;
        create.type   = type;
        VkAccelerationStructureKHR tree;
        Must(d.createTree(d.device, &create, nullptr, &tree), "vkCreateAccelerationStructureKHR");
        d.trees.push_back(tree);

        Buffer scratch                                        = Make(sizes.buildScratchSize + d.scratchAlignment);
        info.dstAccelerationStructure                         = tree;
        info.scratchData.deviceAddress                        = (scratch.address + d.scratchAlignment - 1) / d.scratchAlignment * d.scratchAlignment;
        const VkAccelerationStructureBuildRangeInfoKHR* first = ranges.data();
        d.Begin();
        d.buildTrees(d.commands, 1, &info, &first);
        Submit();
        Free(scratch);

        VkAccelerationStructureDeviceAddressInfoKHR at{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        at.accelerationStructure = tree;
        return d.treeAddress(d.device, &at);
    };

    VkAccelerationStructureGeometryKHR       geometry[2];
    VkAccelerationStructureBuildRangeInfoKHR ranges[2]{};
    const uint32_t                           counts[2] = {t.solid, t.holed};
    for (int i = 0; i < 2; ++i) {
        geometry[i]              = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry[i].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        // A triangle is asked about once for each ray that crosses it, never twice: a hole's, and any where faces are counted.
        geometry[i].flags                  = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR | (i ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR);
        auto& triangles                    = geometry[i].geometry.triangles;
        triangles                          = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
        triangles.vertexFormat             = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexStride             = 12;
        triangles.maxVertex                = t.vertices ? t.vertices - 1 : 0;
        triangles.indexType                = VK_INDEX_TYPE_UINT32;
        triangles.vertexData.deviceAddress = t.positions;
        triangles.indexData.deviceAddress  = t.indices + (i ? 12ull * t.solid : 0ull);
        ranges[i].primitiveCount           = counts[i];
    }
    const uint64_t bottom = Build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometry, counts, ranges);

    VkAccelerationStructureInstanceKHR instance{};
    for (int i = 0; i < 3; ++i) instance.transform.matrix[i][i] = 1.0f;
    instance.mask                           = 0xff;
    instance.flags                          = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    instance.accelerationStructureReference = bottom;
    Buffer instances                        = Make(std::vector{instance});

    VkAccelerationStructureGeometryKHR top{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    top.geometryType                                   = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    top.geometry.instances                             = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    top.geometry.instances.data.deviceAddress          = instances.address;
    const uint32_t                                 one = 1;
    const VkAccelerationStructureBuildRangeInfoKHR oneRange{1, 0, 0, 0};
    const uint64_t                                 tree = Build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, {&top, 1}, {&one, 1}, {&oneRange, 1});
    Free(instances);
    return tree;
}

Gpu::Program Gpu::Load(std::span<const uint32_t> spirv, uint32_t pushBytes) {
    Data&                      d = *data_;
    Program                    p;
    const VkPushConstantRange  push{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges    = &push;
    Must(vkCreatePipelineLayout(d.device, &layout, nullptr, &p.layout), "vkCreatePipelineLayout");
    VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    code.codeSize = spirv.size_bytes();
    code.pCode    = spirv.data();
    VkShaderModule module;
    Must(vkCreateShaderModule(d.device, &code, nullptr, &module), "vkCreateShaderModule");
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage        = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName  = "main";
    info.layout       = p.layout;
    Must(vkCreateComputePipelines(d.device, VK_NULL_HANDLE, 1, &info, nullptr, &p.pipeline), "vkCreateComputePipelines");
    vkDestroyShaderModule(d.device, module, nullptr);
    d.programs.push_back(p);
    return p;
}

double Gpu::Run(const Program& program, const void* push, uint32_t pushBytes, uint32_t groups) {
    bake::Aside::Check();
    Data& d = *data_;
    d.Begin();
    vkCmdResetQueryPool(d.commands, d.clock, 0, 2);
    vkCmdBindPipeline(d.commands, VK_PIPELINE_BIND_POINT_COMPUTE, program.pipeline);
    vkCmdPushConstants(d.commands, program.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes, push);
    vkCmdWriteTimestamp2(d.commands, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, d.clock, 0);
    vkCmdDispatch(d.commands, groups, 1, 1);
    vkCmdWriteTimestamp2(d.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, d.clock, 1);
    Submit();
    uint64_t ticks[2] = {};
    Must(vkGetQueryPoolResults(d.device, d.clock, 0, 2, sizeof ticks, ticks, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
         "vkGetQueryPoolResults");
    return static_cast<double>(ticks[1] - ticks[0]) * d.tick;
}

}  // namespace se::bake::gpu
