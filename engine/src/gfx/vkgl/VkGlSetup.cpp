// The Vulkan instance and device of the GL-on-Vulkan backend: which card, what is switched on, and the memory allocator.
#if SE_HAS_VULKAN
#include <cstdlib>
#include <cstring>
#include <map>

#include "VkGlCore.h"
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "engine/Log.h"

namespace se::vkgl {
namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL DebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    constexpr int                 kOfAKind = 8;  // (each hazard between commands has the same number)
    static std::map<int32_t, int> seen;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && ++seen[data->messageIdNumber] <= kOfAKind)
        SE_LOG_WARN("[vk] {}", data->pMessage ? data->pMessage : "");
    return VK_FALSE;
}

bool HasExt(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& e : list)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::vector<VkExtensionProperties> ExtensionsOf(VkPhysicalDevice device) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> all(n);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &n, all.data());
    return all;
}

}  // namespace

bool CreateInstance(bool validation) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Monster Engine";
    app.pEngineName      = "Monster Engine";
    app.apiVersion       = VK_API_VERSION_1_4;
    uint32_t     glfwCount = 0;
    const char** glfwExts  = glfwGetRequiredInstanceExtensions(&glfwCount);
    if (!glfwExts) {
        SE_LOG_ERROR("[vkgl] GLFW has no Vulkan surface support");
        return false;
    }
    std::vector<const char*> exts(glfwExts, glfwExts + glfwCount);
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> avail(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, avail.data());
    const bool debugUtils = HasExt(avail, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (debugUtils) exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    std::vector<const char*> layers;
    if (validation) layers.push_back("VK_LAYER_KHRONOS_validation");
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo        = &app;
    ci.enabledExtensionCount   = static_cast<uint32_t>(exts.size());
    ci.ppEnabledExtensionNames = exts.data();
    ci.enabledLayerCount       = static_cast<uint32_t>(layers.size());
    ci.ppEnabledLayerNames     = layers.data();
    VkResult r = vkCreateInstance(&ci, nullptr, &g->instance);
    if (r != VK_SUCCESS && validation) {
        SE_LOG_WARN("[vkgl] no validation layer, going on without it");
        ci.enabledLayerCount = 0;
        validation           = false;
        r                    = vkCreateInstance(&ci, nullptr, &g->instance);
    }
    if (!Check(r, "vkCreateInstance")) return false;
    if (debugUtils) {
        g->SetDebugUtilsObjectNameEXT =
            (PFN_vkSetDebugUtilsObjectNameEXT)vkGetInstanceProcAddr(g->instance, "vkSetDebugUtilsObjectNameEXT");
        g->CmdBeginDebugUtilsLabelEXT =
            (PFN_vkCmdBeginDebugUtilsLabelEXT)vkGetInstanceProcAddr(g->instance, "vkCmdBeginDebugUtilsLabelEXT");
        g->CmdEndDebugUtilsLabelEXT =
            (PFN_vkCmdEndDebugUtilsLabelEXT)vkGetInstanceProcAddr(g->instance, "vkCmdEndDebugUtilsLabelEXT");
    }
    if (validation && debugUtils) {
        VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mi.pfnUserCallback = DebugMessage;
        auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g->instance, "vkCreateDebugUtilsMessengerEXT");
        if (create) create(g->instance, &mi, nullptr, &g->messenger);
    }
    return true;
}

namespace {

const char* const kDeviceExts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    VK_EXT_SHADER_OBJECT_EXTENSION_NAME,
    VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME,
};

}  // namespace

// A device with what the backend needs, looked for before the window exists: without one the
// window gets a GL context instead. (Presenting to the window is checked later, at Install.)
bool DeviceUsable() {
    if (!glfwVulkanSupported()) {  // no Vulkan loader (vulkan-1.dll is delay-loaded)
        SE_LOG_WARN("[vkgl] no Vulkan loader");
        return false;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    VkInstance inst     = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &inst) != VK_SUCCESS) {
        SE_LOG_WARN("[vkgl] no Vulkan 1.4 instance");
        return false;
    }
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> list(n);
    vkEnumeratePhysicalDevices(inst, &n, list.data());
    bool usable = false;
    for (VkPhysicalDevice d : list) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        if (p.apiVersion < VK_API_VERSION_1_4) continue;
        const std::vector<VkExtensionProperties> exts = ExtensionsOf(d);
        bool ok = true;
        for (const char* e : kDeviceExts) ok = ok && HasExt(exts, e);
        if (!ok) continue;
        VkPhysicalDeviceDepthClipControlFeaturesEXT clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
        VkPhysicalDeviceShaderObjectFeaturesEXT     so{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
        VkPhysicalDeviceVulkan13Features            f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2                   f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext  = &f13;
        f13.pNext = &so;
        so.pNext  = &clip;
        vkGetPhysicalDeviceFeatures2(d, &f2);
        if (so.shaderObject && clip.depthClipControl && f13.dynamicRendering && f13.synchronization2) usable = true;
    }
    vkDestroyInstance(inst, nullptr);
    if (!usable) SE_LOG_WARN("[vkgl] no Vulkan 1.4 device with shader objects, depth clip control, dynamic rendering and sync2");
    return usable;
}

bool PickDevice() {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g->instance, &n, nullptr);
    std::vector<VkPhysicalDevice> list(n);
    vkEnumeratePhysicalDevices(g->instance, &n, list.data());
    int best = -1, bestScore = -1;
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(list[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_4) continue;
        const std::vector<VkExtensionProperties> exts = ExtensionsOf(list[i]);
        bool ok = true;
        for (const char* e : kDeviceExts) ok = ok && HasExt(exts, e);
        if (!ok) continue;
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(list[i], &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(list[i], &qn, qs.data());
        for (uint32_t q = 0; q < qn; ++q) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(list[i], q, g->surface, &present);
            if (!present || !(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(qs[q].queueFlags & VK_QUEUE_COMPUTE_BIT))
                continue;
            const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if (score > bestScore) {
                bestScore      = score;
                best           = static_cast<int>(i);
                g->queueFamily = q;
            }
            break;
        }
    }
    if (best < 0) {
        SE_LOG_ERROR("[vkgl] no Vulkan 1.4 device with shader objects and depth clip control");
        return false;
    }
    g->phys = list[best];
    vkGetPhysicalDeviceProperties(g->phys, &g->props);
    g->maxAniso = g->props.limits.maxSamplerAnisotropy;
    const std::vector<VkExtensionProperties> exts = ExtensionsOf(g->phys);
    g->customBorder = HasExt(exts, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    SE_LOG_WARN("[vkgl] device: {} (driver {}.{}), Vulkan {}.{}", g->props.deviceName,
                VK_API_VERSION_MAJOR(g->props.driverVersion), VK_API_VERSION_MINOR(g->props.driverVersion),
                VK_API_VERSION_MAJOR(g->props.apiVersion), VK_API_VERSION_MINOR(g->props.apiVersion));
    return true;
}

namespace {

// What VkGlOverdraw.cpp's shaders use.
bool CanCountOverdraw(const std::vector<VkExtensionProperties>& extensions) {
    if (!HasExt(extensions, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME)) return false;
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT inter{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    VkPhysicalDeviceFeatures2                          features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &inter};
    vkGetPhysicalDeviceFeatures2(g->phys, &features);
    VkPhysicalDeviceVulkan11Properties groups{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
    VkPhysicalDeviceProperties2        props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &groups};
    vkGetPhysicalDeviceProperties2(g->phys, &props);
    return inter.fragmentShaderPixelInterlock && features.features.fragmentStoresAndAtomics &&
           (groups.subgroupSupportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) && (groups.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT);
}

// What a device can do, or what is asked of it: Vulkan's structures in one chain.
struct DeviceFeatures {
    VkPhysicalDeviceFeatures2                               core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features                        v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features                        v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features                        v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan14Features                        v14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    VkPhysicalDeviceShaderObjectFeaturesEXT                 shaders{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
    VkPhysicalDeviceDepthClipControlFeaturesEXT             clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT            border{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT      interlock{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    VkPhysicalDeviceConditionalRenderingFeaturesEXT         conditional{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDeviceMemoryPriorityFeaturesEXT               priority{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT    pageable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR statistics{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};

    DeviceFeatures() { Chain(v11), Chain(v12), Chain(v13), Chain(v14), Chain(shaders), Chain(clip); }
    DeviceFeatures(const DeviceFeatures&)            = delete;
    DeviceFeatures& operator=(const DeviceFeatures&) = delete;

    template <class T>
    void Chain(T& next) {  // (an extension's only where the device has the extension)
        *last_ = &next;
        last_  = &next.pNext;
    }

private:
    void** last_ = &core.pNext;
};

// Only what the backend uses: each feature that is on can add state that must be set before a draw with shader objects.
void AskCore(const VkPhysicalDeviceFeatures& has, VkPhysicalDeviceFeatures& on) {
    on.samplerAnisotropy                    = has.samplerAnisotropy;
    on.fillModeNonSolid                     = has.fillModeNonSolid;
    on.wideLines                            = has.wideLines;
    on.independentBlend                     = has.independentBlend;
    on.imageCubeArray                       = has.imageCubeArray;
    on.shaderStorageImageExtendedFormats    = has.shaderStorageImageExtendedFormats;
    on.shaderStorageImageReadWithoutFormat  = has.shaderStorageImageReadWithoutFormat;
    on.shaderStorageImageWriteWithoutFormat = has.shaderStorageImageWriteWithoutFormat;
    on.fragmentStoresAndAtomics             = has.fragmentStoresAndAtomics;
    on.vertexPipelineStoresAndAtomics       = has.vertexPipelineStoresAndAtomics;
    on.multiDrawIndirect                    = has.multiDrawIndirect;
    on.drawIndirectFirstInstance            = has.drawIndirectFirstInstance;
    on.shaderClipDistance                   = has.shaderClipDistance;
    on.shaderImageGatherExtended            = has.shaderImageGatherExtended;
    on.textureCompressionBC                 = has.textureCompressionBC;
    on.depthBiasClamp                       = has.depthBiasClamp;
    on.shaderInt64                          = has.shaderInt64;
    on.shaderFloat64                        = has.shaderFloat64;
    on.pipelineStatisticsQuery              = has.pipelineStatisticsQuery;
}

void AskVersions(const DeviceFeatures& has, DeviceFeatures& on) {
    on.v11.shaderDrawParameters = has.v11.shaderDrawParameters;
    on.v12.hostQueryReset                            = has.v12.hostQueryReset;
    on.v12.shaderOutputLayer                         = has.v12.shaderOutputLayer;
    on.v12.shaderOutputViewportIndex                 = has.v12.shaderOutputViewportIndex;
    on.v12.drawIndirectCount                         = has.v12.drawIndirectCount;
    on.v12.scalarBlockLayout                         = has.v12.scalarBlockLayout;
    on.v12.timelineSemaphore                         = has.v12.timelineSemaphore;
    on.v12.bufferDeviceAddress                       = has.v12.bufferDeviceAddress;
    on.v12.descriptorIndexing                        = has.v12.descriptorIndexing;
    on.v12.runtimeDescriptorArray                    = has.v12.runtimeDescriptorArray;
    on.v12.shaderSampledImageArrayNonUniformIndexing = has.v12.shaderSampledImageArrayNonUniformIndexing;
    on.v12.descriptorBindingPartiallyBound           = has.v12.descriptorBindingPartiallyBound;
    on.v12.uniformAndStorageBuffer8BitAccess         = has.v12.uniformAndStorageBuffer8BitAccess;
    on.v12.storageBuffer8BitAccess                   = has.v12.storageBuffer8BitAccess;
    on.v12.shaderFloat16                             = has.v12.shaderFloat16;
    on.v12.shaderInt8                                = has.v12.shaderInt8;
    on.v13.dynamicRendering               = VK_TRUE;
    on.v13.synchronization2               = VK_TRUE;
    on.v13.maintenance4                   = has.v13.maintenance4;
    on.v13.shaderDemoteToHelperInvocation = has.v13.shaderDemoteToHelperInvocation;
    on.v13.shaderTerminateInvocation      = has.v13.shaderTerminateInvocation;
    on.v14.vertexAttributeInstanceRateDivisor     = has.v14.vertexAttributeInstanceRateDivisor;
    on.v14.vertexAttributeInstanceRateZeroDivisor = has.v14.vertexAttributeInstanceRateZeroDivisor;
    on.v14.indexTypeUint8                         = has.v14.indexTypeUint8;
    on.v14.maintenance5                           = has.v14.maintenance5;
    on.shaders.shaderObject  = VK_TRUE;
    on.clip.depthClipControl = VK_TRUE;
}

// What to keep on the card when it is full: with the second one the driver moves single allocations, not the program's all.
void AskMemoryPriority(const std::vector<VkExtensionProperties>& there, DeviceFeatures& on, std::vector<const char*>& extensions) {
    const char* asked = std::getenv("SE_VK_MEMORY_PRIORITY");
    if ((asked && asked[0] == '0') || !HasExt(there, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME)) return;
    extensions.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
    on.priority.memoryPriority = VK_TRUE;
    on.Chain(on.priority);
    g->memoryPriority = true;
    if (!HasExt(there, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME)) return;
    extensions.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
    on.pageable.pageableDeviceLocalMemory = VK_TRUE;
    on.Chain(on.pageable);
}

// The extensions the backend can do without, and their features.
void AskOptional(const std::vector<VkExtensionProperties>& there, const DeviceFeatures& has, DeviceFeatures& on, std::vector<const char*>& extensions) {
    g->customBorder = g->customBorder && has.border.customBorderColors && has.border.customBorderColorWithoutFormat;
    if (g->customBorder) {
        extensions.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
        on.border.customBorderColors = on.border.customBorderColorWithoutFormat = VK_TRUE;
        on.Chain(on.border);
    }
    if (HasExt(there, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    AskMemoryPriority(there, on, extensions);
    const char* skip = std::getenv("SE_VK_CONDITIONAL");
    if (!(skip && skip[0] == '0') && HasExt(there, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
        on.conditional.conditionalRendering = VK_TRUE;  // (the extension's one required feature)
        on.Chain(on.conditional);
        g->conditional = true;
    }
    // SE_VK_SHADER_STATS=1: each program's registers and instructions, as the driver reports them.
    const char* stats = std::getenv("SE_VK_SHADER_STATS");
    if (stats && stats[0] == '1' && HasExt(there, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        on.statistics.pipelineExecutableInfo = VK_TRUE;
        on.Chain(on.statistics);
        g->shaderStats = true;
    }
    if (CanCountOverdraw(there)) {
        extensions.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
        on.interlock.fragmentShaderPixelInterlock = VK_TRUE;
        on.Chain(on.interlock);
        g->interlock = true;
    }
}

bool LoadFunctions() {
#define SE_VKGL_LOAD(name) g->name = (PFN_vk##name)vkGetDeviceProcAddr(g->dev, "vk" #name)
    SE_VKGL_LOAD(CreateShadersEXT);
    if (g->shaderStats) {
        SE_VKGL_LOAD(GetPipelineExecutablePropertiesKHR);
        SE_VKGL_LOAD(GetPipelineExecutableStatisticsKHR);
    }
    if (g->conditional) {
        SE_VKGL_LOAD(CmdBeginConditionalRenderingEXT);
        SE_VKGL_LOAD(CmdEndConditionalRenderingEXT);
    }
    SE_VKGL_LOAD(DestroyShaderEXT);
    SE_VKGL_LOAD(CmdBindShadersEXT);
    SE_VKGL_LOAD(CmdSetVertexInputEXT);
    SE_VKGL_LOAD(CmdSetPolygonModeEXT);
    SE_VKGL_LOAD(CmdSetRasterizationSamplesEXT);
    SE_VKGL_LOAD(CmdSetSampleMaskEXT);
    SE_VKGL_LOAD(CmdSetAlphaToCoverageEnableEXT);
    SE_VKGL_LOAD(CmdSetAlphaToOneEnableEXT);
    SE_VKGL_LOAD(CmdSetLogicOpEnableEXT);
    SE_VKGL_LOAD(CmdSetColorBlendEnableEXT);
    SE_VKGL_LOAD(CmdSetColorBlendEquationEXT);
    SE_VKGL_LOAD(CmdSetColorWriteMaskEXT);
    SE_VKGL_LOAD(CmdSetDepthClampEnableEXT);
    SE_VKGL_LOAD(CmdSetDepthClipNegativeOneToOneEXT);
#undef SE_VKGL_LOAD
    if (!g->CreateShadersEXT || !g->CmdBindShadersEXT || !g->CmdSetVertexInputEXT || !g->CmdSetColorBlendEnableEXT ||
        !g->CmdSetDepthClipNegativeOneToOneEXT) {
        SE_LOG_ERROR("[vkgl] shader object entry points missing");
        return false;
    }

    return true;
}

bool CreateAllocator(const std::vector<VkExtensionProperties>& there, bool addresses) {
    VmaVulkanFunctions vf{};
    vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vf.vkGetDeviceProcAddr   = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo ai{};
    ai.physicalDevice   = g->phys;
    ai.device           = g->dev;
    ai.instance         = g->instance;
    ai.vulkanApiVersion = VK_API_VERSION_1_3;
    ai.pVulkanFunctions = &vf;
    if (HasExt(there, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) ai.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    if (g->memoryPriority) ai.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT;
    if (addresses) ai.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    return Check(vmaCreateAllocator(&ai, &g->vma), "vmaCreateAllocator");
}

}  // namespace

bool CreateDevice() {
    DeviceFeatures has;
    if (g->customBorder) has.Chain(has.border);
    vkGetPhysicalDeviceFeatures2(g->phys, &has.core);
    if (!has.shaders.shaderObject || !has.clip.depthClipControl || !has.v13.dynamicRendering || !has.v13.synchronization2) {
        SE_LOG_ERROR("[vkgl] device lacks shader objects, depth clip control, dynamic rendering or sync2");
        return false;
    }
    DeviceFeatures on;
    AskCore(has.core.features, on.core.features);
    AskVersions(has, on);
    g->blockTextures  = has.core.features.textureCompressionBC == VK_TRUE;
    g->passStatistics = has.core.features.pipelineStatisticsQuery == VK_TRUE;
    const std::vector<VkExtensionProperties> there = ExtensionsOf(g->phys);
    std::vector<const char*>                 extensions(std::begin(kDeviceExts), std::end(kDeviceExts));
    AskOptional(there, has, on, extensions);

    const float             priority = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = g->queueFamily;
    qi.queueCount       = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pNext                   = &on.core;
    di.queueCreateInfoCount    = 1;
    di.pQueueCreateInfos       = &qi;
    di.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    di.ppEnabledExtensionNames = extensions.data();
    if (!Check(vkCreateDevice(g->phys, &di, nullptr, &g->dev), "vkCreateDevice")) return false;
    vkGetDeviceQueue(g->dev, g->queueFamily, 0, &g->queue);
    return LoadFunctions() && CreateAllocator(there, on.v12.bufferDeviceAddress);
}

}  // namespace se::vkgl
#endif
