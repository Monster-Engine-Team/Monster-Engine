// Vulkan device, window swapchain, frames in flight, per-frame ring memory, submission and present
// for the GL-on-Vulkan backend.
#include "engine/renderer/GpuMarks.h"
#include "engine/perf/FrameLog.h"
#include "engine/gfx/VkGl.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>

#if SE_HAS_VULKAN
#include "VkGlCore.h"
#include "VkGlOverdraw.h"
#define GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "engine/Log.h"

// The precompiled header brings glfw3.h in before vulkan.h, which hides GLFW's Vulkan functions.
extern "C" VkResult glfwCreateWindowSurface(VkInstance, GLFWwindow*, const VkAllocationCallbacks*, VkSurfaceKHR*);
#endif

namespace se::vkgl {

#if !SE_HAS_VULKAN
bool Requested() { return false; }
void SetWindowHints() {}
bool Install(GLFWwindow*) { return false; }
bool Active() { return false; }
void BeginOverlap() {}
void EndOverlap() {}
void Present() {}
void PresentTexture(GLFWwindow*, unsigned) {}
void ForgetWindow(GLFWwindow*) {}
void SetSwapInterval(int) {}
void Shutdown() {}
void PassesBegin(uint32_t) {}
void ReadLater(unsigned, const std::shared_ptr<Arrival>&) {}
void PassEnd(const char*) {}
void LogMemory(bool) {}
}  // namespace se::vkgl
#else

Ctx* g = nullptr;
void* GetProc(const char* name);  // VkGlEntry.cpp
void  DestroyAll();               // VkGlEntry.cpp: GL objects still alive at shutdown

namespace {

constexpr VkDeviceSize kRingChunk = 32ull << 20;
constexpr int          kRingIdle  = 2;   // turns of a frame without use before a chunk is given back

bool Check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return true;
    SE_LOG_ERROR("[vkgl] {} failed: VkResult {}", what, static_cast<int>(r));
    return false;
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    static std::set<int32_t> seen;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && seen.size() < 4096 &&
        seen.insert(data->messageIdNumber).second)
        SE_LOG_WARN("[vk] {}", data->pMessage ? data->pMessage : "");
    return VK_FALSE;
}

bool HasExt(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& e : list)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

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

const char* kDeviceExts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    VK_EXT_SHADER_OBJECT_EXTENSION_NAME,
    VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME,
};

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
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(d, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> exts(en);
        vkEnumerateDeviceExtensionProperties(d, nullptr, &en, exts.data());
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
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(list[i], nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> exts(en);
        vkEnumerateDeviceExtensionProperties(list[i], nullptr, &en, exts.data());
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
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> exts(en);
    vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &en, exts.data());
    g->customBorder = HasExt(exts, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    SE_LOG_WARN("[vkgl] device: {} (driver {}.{}), Vulkan {}.{}", g->props.deviceName,
                VK_API_VERSION_MAJOR(g->props.driverVersion), VK_API_VERSION_MINOR(g->props.driverVersion),
                VK_API_VERSION_MAJOR(g->props.apiVersion), VK_API_VERSION_MINOR(g->props.apiVersion));
    return true;
}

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

bool CreateDevice() {
    // What the device has, then only what the backend uses switched on (each enabled feature can
    // add state that must be set before a draw with shader objects).
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceDepthClipControlFeaturesEXT  clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceShaderObjectFeaturesEXT      so{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
    VkPhysicalDeviceVulkan14Features             f14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    VkPhysicalDeviceVulkan13Features             f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features             f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features             f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2                    f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext  = &f11;
    f11.pNext = &f12;
    f12.pNext = &f13;
    f13.pNext = &f14;
    f14.pNext = &so;
    so.pNext  = &clip;
    clip.pNext = g->customBorder ? &border : nullptr;
    vkGetPhysicalDeviceFeatures2(g->phys, &f2);
    if (!so.shaderObject || !clip.depthClipControl || !f13.dynamicRendering || !f13.synchronization2) {
        SE_LOG_ERROR("[vkgl] device lacks shader objects, depth clip control, dynamic rendering or sync2");
        return false;
    }
    VkPhysicalDeviceFeatures has = f2.features;
    VkPhysicalDeviceFeatures on{};
    on.samplerAnisotropy                       = has.samplerAnisotropy;
    on.fillModeNonSolid                        = has.fillModeNonSolid;
    on.wideLines                               = has.wideLines;
    on.independentBlend                        = has.independentBlend;
    on.imageCubeArray                          = has.imageCubeArray;
    on.shaderStorageImageExtendedFormats       = has.shaderStorageImageExtendedFormats;
    on.shaderStorageImageReadWithoutFormat     = has.shaderStorageImageReadWithoutFormat;
    on.shaderStorageImageWriteWithoutFormat    = has.shaderStorageImageWriteWithoutFormat;
    on.fragmentStoresAndAtomics                = has.fragmentStoresAndAtomics;
    on.vertexPipelineStoresAndAtomics          = has.vertexPipelineStoresAndAtomics;
    on.multiDrawIndirect                       = has.multiDrawIndirect;
    on.drawIndirectFirstInstance               = has.drawIndirectFirstInstance;
    on.shaderClipDistance                      = has.shaderClipDistance;
    on.shaderImageGatherExtended               = has.shaderImageGatherExtended;
    on.textureCompressionBC                    = has.textureCompressionBC;
    g->blockTextures                           = has.textureCompressionBC == VK_TRUE;
    on.depthBiasClamp                          = has.depthBiasClamp;
    on.shaderInt64                             = has.shaderInt64;
    on.shaderFloat64                           = has.shaderFloat64;
    on.pipelineStatisticsQuery                 = has.pipelineStatisticsQuery;
    g->passStatistics                          = has.pipelineStatisticsQuery;
    VkPhysicalDeviceVulkan11Features e11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    e11.shaderDrawParameters = f11.shaderDrawParameters;
    VkPhysicalDeviceVulkan12Features e12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    e12.hostQueryReset         = f12.hostQueryReset;
    e12.shaderOutputLayer      = f12.shaderOutputLayer;
    e12.shaderOutputViewportIndex = f12.shaderOutputViewportIndex;
    e12.drawIndirectCount      = f12.drawIndirectCount;
    e12.scalarBlockLayout      = f12.scalarBlockLayout;
    e12.timelineSemaphore      = f12.timelineSemaphore;
    e12.bufferDeviceAddress    = f12.bufferDeviceAddress;
    e12.descriptorIndexing     = f12.descriptorIndexing;
    e12.runtimeDescriptorArray = f12.runtimeDescriptorArray;
    e12.shaderSampledImageArrayNonUniformIndexing = f12.shaderSampledImageArrayNonUniformIndexing;
    e12.descriptorBindingPartiallyBound = f12.descriptorBindingPartiallyBound;
    e12.uniformAndStorageBuffer8BitAccess = f12.uniformAndStorageBuffer8BitAccess;
    e12.storageBuffer8BitAccess = f12.storageBuffer8BitAccess;
    e12.shaderFloat16          = f12.shaderFloat16;
    e12.shaderInt8             = f12.shaderInt8;
    VkPhysicalDeviceVulkan13Features e13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    e13.dynamicRendering   = VK_TRUE;
    e13.synchronization2   = VK_TRUE;
    e13.maintenance4       = f13.maintenance4;
    e13.shaderDemoteToHelperInvocation = f13.shaderDemoteToHelperInvocation;
    e13.shaderTerminateInvocation      = f13.shaderTerminateInvocation;
    VkPhysicalDeviceVulkan14Features e14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    e14.vertexAttributeInstanceRateDivisor     = f14.vertexAttributeInstanceRateDivisor;
    e14.vertexAttributeInstanceRateZeroDivisor = f14.vertexAttributeInstanceRateZeroDivisor;
    e14.indexTypeUint8                         = f14.indexTypeUint8;
    e14.maintenance5                           = f14.maintenance5;
    VkPhysicalDeviceShaderObjectFeaturesEXT     eso{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
    eso.shaderObject = VK_TRUE;
    VkPhysicalDeviceDepthClipControlFeaturesEXT eclip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    eclip.depthClipControl = VK_TRUE;
    VkPhysicalDeviceCustomBorderColorFeaturesEXT eborder{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    eborder.customBorderColors             = border.customBorderColors;
    eborder.customBorderColorWithoutFormat = border.customBorderColorWithoutFormat;
    g->customBorder = g->customBorder && border.customBorderColors && border.customBorderColorWithoutFormat;
    VkPhysicalDeviceFeatures2 e2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    e2.features = on;
    e2.pNext    = &e11;
    e11.pNext   = &e12;
    e12.pNext   = &e13;
    e13.pNext   = &e14;
    e14.pNext   = &eso;
    eso.pNext   = &eclip;
    eclip.pNext = g->customBorder ? &eborder : nullptr;

    std::vector<const char*> exts(std::begin(kDeviceExts), std::end(kDeviceExts));
    if (g->customBorder) exts.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> avail(en);
    vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &en, avail.data());
    if (HasExt(avail, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) exts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    // SE_VK_SHADER_STATS=1: each program's registers and instructions, as the driver reports them.
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR estats{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    if (const char* v = std::getenv("SE_VK_SHADER_STATS"); v && v[0] == '1' && HasExt(avail, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
        exts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        estats.pipelineExecutableInfo = VK_TRUE;
        VkBaseOutStructure* last = reinterpret_cast<VkBaseOutStructure*>(&e2);
        while (last->pNext) last = last->pNext;
        last->pNext     = reinterpret_cast<VkBaseOutStructure*>(&estats);
        g->shaderStats = true;
    }

    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT einter{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    if (CanCountOverdraw(avail)) {
        exts.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
        einter.fragmentShaderPixelInterlock = VK_TRUE;
        einter.pNext = e2.pNext, e2.pNext = &einter;
        g->interlock = true;
    }

    const float             prio = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = g->queueFamily;
    qi.queueCount       = 1;
    qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pNext                   = &e2;
    di.queueCreateInfoCount    = 1;
    di.pQueueCreateInfos       = &qi;
    di.enabledExtensionCount   = static_cast<uint32_t>(exts.size());
    di.ppEnabledExtensionNames = exts.data();
    if (!Check(vkCreateDevice(g->phys, &di, nullptr, &g->dev), "vkCreateDevice")) return false;
    vkGetDeviceQueue(g->dev, g->queueFamily, 0, &g->queue);

#define SE_VKGL_LOAD(name) g->name = (PFN_vk##name)vkGetDeviceProcAddr(g->dev, "vk" #name)
    SE_VKGL_LOAD(CreateShadersEXT);
    if (g->shaderStats) {
        SE_VKGL_LOAD(GetPipelineExecutablePropertiesKHR);
        SE_VKGL_LOAD(GetPipelineExecutableStatisticsKHR);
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

    VmaVulkanFunctions vf{};
    vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vf.vkGetDeviceProcAddr   = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo ai{};
    ai.physicalDevice   = g->phys;
    ai.device           = g->dev;
    ai.instance         = g->instance;
    ai.vulkanApiVersion = VK_API_VERSION_1_3;
    ai.pVulkanFunctions = &vf;
    if (HasExt(avail, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) ai.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    if (e12.bufferDeviceAddress) ai.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    return Check(vmaCreateAllocator(&ai, &g->vma), "vmaCreateAllocator");
}

void DestroySwapchainParts() {
    for (VkSemaphore s : g->swapDone) vkDestroySemaphore(g->dev, s, nullptr);
    g->swapDone.clear();
    g->swapImages.clear();
}

// A window's surface with pictures to show. Null (and `extent` empty): the window is minimised.
bool NewSwapchain(GLFWwindow* window, VkSurfaceKHR surface, int interval, VkSwapchainKHR old, VkSwapchainKHR& made,
                  VkFormat& format, VkExtent2D& extent) {
    made = VK_NULL_HANDLE;
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->phys, surface, &caps);
    extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        int w = 0, h = 0;
        glfwGetFramebufferSize(window, &w, &h);
        extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    }
    if (extent.width == 0 || extent.height == 0) return true;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, surface, &n, formats.data());
    VkSurfaceFormatKHR fmt = formats[0];
    for (const auto& f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            fmt = f;
            break;
        }
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, surface, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (interval == 0) {
        for (VkPresentModeKHR m : modes)
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
        if (mode == VK_PRESENT_MODE_FIFO_KHR)
            for (VkPresentModeKHR m : modes)
                if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
    }
    uint32_t count = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface          = surface;
    ci.minImageCount    = count;
    ci.imageFormat      = fmt.format;
    ci.imageColorSpace  = fmt.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform     = caps.currentTransform;
    ci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode      = mode;
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = old;
    format              = fmt.format;
    return Check(vkCreateSwapchainKHR(g->dev, &ci, nullptr, &made), "vkCreateSwapchainKHR");
}

// Its pictures, and a semaphore for each.
void SwapchainParts(VkSwapchainKHR sc, std::vector<VkImage>& images, std::vector<VkSemaphore>& done) {
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(g->dev, sc, &n, nullptr);
    images.resize(n);
    vkGetSwapchainImagesKHR(g->dev, sc, &n, images.data());
    done.resize(n);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : done) vkCreateSemaphore(g->dev, &si, nullptr, &s);
}

bool CreateSwapchain() {
    SE_FRAME_SCOPE("vk: make swapchain");
    vkDeviceWaitIdle(g->dev);
    VkSwapchainKHR sc     = VK_NULL_HANDLE;
    VkFormat       format = g->swapFormat;
    VkExtent2D     extent{};
    g->swapDirty = false;
    if (!NewSwapchain(g->window, g->surface, g->swapInterval, g->swapchain, sc, format, extent)) return false;
    g->swapExtent = extent;
    if (!sc) return true;  // minimised
    if (g->swapchain) vkDestroySwapchainKHR(g->dev, g->swapchain, nullptr);
    DestroySwapchainParts();
    g->swapchain  = sc;
    g->swapFormat = format;
    SwapchainParts(sc, g->swapImages, g->swapDone);
    return true;
}

bool CreateFrames() {
    for (FrameRes& f : g->frames) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pi.queueFamilyIndex = g->queueFamily;
        if (!Check(vkCreateCommandPool(g->dev, &pi, nullptr, &f.pool), "vkCreateCommandPool")) return false;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(g->dev, &fi, nullptr, &f.fence);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(g->dev, &si, nullptr, &f.acquired);
    }
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(g->dev, &fi, nullptr, &g->flushFence);
    for (int i = 0; i < 2; ++i) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType  = i == 0 ? VK_QUERY_TYPE_TIMESTAMP : VK_QUERY_TYPE_OCCLUSION;
        qi.queryCount = Ctx::kQueriesPerFrame * kFrames;
        vkCreateQueryPool(g->dev, &qi, nullptr, &g->queryPools[i]);
        vkResetQueryPool(g->dev, g->queryPools[i], 0, qi.queryCount);
    }
    // Attributes a shader reads that no array feeds read GL's default (0, 0, 0, 1).
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = 64;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (!Check(vmaCreateBuffer(g->vma, &bi, &ac, &g->zeroBuf, &g->zeroAlloc, &info), "zero buffer")) return false;
    const float fz[4] = {0, 0, 0, 1};
    const int   iz[4] = {0, 0, 0, 1};
    std::memcpy(info.pMappedData, fz, 16);
    std::memcpy(static_cast<uint8_t*>(info.pMappedData) + 16, iz, 16);
    return true;
}

}  // namespace

void SetWindowHints() { glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API); }

bool Active() { return g != nullptr; }

FrameRes& Frame() { return g->frames[g->frameIndex]; }

void LogOnce(const std::string& what) {
    static std::mutex            lock;  // (the calling thread asks too)
    static std::set<std::string> seen;
    std::lock_guard              held(lock);
    if (seen.size() < 2048 && seen.insert(what).second) SE_LOG_WARN("[vkgl] {}", what);
}

void DeferDelete(std::function<void()> fn) { Frame().deletes.push_back(std::move(fn)); }

VkCommandBuffer Cmd() {
    if (g->cmd) return g->cmd;
    FrameRes& f = Frame();
    if (f.cmdUsed == f.cmds.size()) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool        = f.pool;
        ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer c     = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(g->dev, &ai, &c);
        f.cmds.push_back(c);
    }
    g->cmd = f.cmds[f.cmdUsed++];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g->cmd, &bi);
    g->dynDirty             = true;
    g->boundGraphics        = nullptr;
    g->boundCompute         = nullptr;
    g->boundVertexInputHash = 0;
    TallyResume();
    g->pendingBarrier       = true;  // order against whatever the queue ran before
    return g->cmd;
}

void MarkWritten() { g->pendingBarrier = true; }

void Barrier(bool dispatch) {
    if (g->overlapWritten && !dispatch) g->pendingBarrier = true;  // (a copy or a draw waits for them)
    if (!g->pendingBarrier) return;
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers    = &mb;
    ++g_tally.barriers;
    vkCmdPipelineBarrier2(Cmd(), &di);
    g->pendingBarrier = g->overlapWritten = false;
}

namespace {
void Submit(VkFence fence, VkSemaphore wait, VkSemaphore signal) {
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    VkSemaphoreSubmitInfo     wi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSemaphoreSubmitInfo     si{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSubmitInfo2             sub{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    if (g->cmd) {
        TallyPause();
        vkEndCommandBuffer(g->cmd);
        cbi.commandBuffer          = g->cmd;
        sub.commandBufferInfoCount = 1;
        sub.pCommandBufferInfos    = &cbi;
    }
    if (wait) {
        wi.semaphore                = wait;
        wi.stageMask                = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        sub.waitSemaphoreInfoCount  = 1;
        sub.pWaitSemaphoreInfos     = &wi;
    }
    if (signal) {
        si.semaphore                 = signal;
        si.stageMask                 = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        sub.signalSemaphoreInfoCount = 1;
        sub.pSignalSemaphoreInfos    = &si;
    }
    Check(vkQueueSubmit2(g->queue, 1, &sub, fence), "vkQueueSubmit2");
    g->cmd = VK_NULL_HANDLE;
    ++g->submitSerial;
}
}  // namespace

void Flush(bool wait) {
    EndScope();
    if (!g->cmd && !wait) return;
    Submit(wait ? g->flushFence : VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);
    if (wait) {
        vkWaitForFences(g->dev, 1, &g->flushFence, VK_TRUE, UINT64_MAX);
        vkResetFences(g->dev, 1, &g->flushFence);
    }
}

Slice RingAlloc(VkDeviceSize size, VkDeviceSize align) {
    FrameRes& f = Frame();
    if (align < 16) align = 16;
    for (;;) {
        if (f.ringCur < f.ring.size()) {
            RingChunk&   c   = f.ring[f.ringCur];
            VkDeviceSize off = (c.used + align - 1) / align * align;
            if (off + size <= c.size) {
                c.used = off + size;
                return {c.buf, off, c.ptr + off};
            }
            ++f.ringCur;
            continue;
        }
        RingChunk          c;
        c.size = std::max(kRingChunk, (size + 0xFFFF) & ~VkDeviceSize(0xFFFF));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size  = c.size;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ac{};
        ac.usage = VMA_MEMORY_USAGE_AUTO;
        ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        if (!Check(vmaCreateBuffer(g->vma, &bi, &ac, &c.buf, &c.alloc, &info), "ring chunk")) return {};
        c.ptr = static_cast<uint8_t*>(info.pMappedData);
        VkMemoryPropertyFlags where = 0;
        vmaGetMemoryTypeProperties(g->vma, info.memoryType, &where);
        MemoryTaken(c.alloc, 0, where & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "upload ring" : "upload ring (in system memory)");
        f.ring.push_back(c);
        f.ringCur = f.ring.size() - 1;
    }
}

void BackbufferResize(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return;
    Texture* c = g->backColor ? Tex(g->backColor) : nullptr;
    if (c && c->width == w && c->height == h) return;
    if (!g->backColor) {
        NewInternalTexture(&g->backColor);
        NewInternalTexture(&g->frontColor);
        NewInternalTexture(&g->backDepth);
        Tex(g->backColor)->name  = "backbuffer color";
        Tex(g->frontColor)->name = "frontbuffer color";
        Tex(g->backDepth)->name  = "backbuffer depth";
    }
    TexImage(*Tex(g->backColor), GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    TexImage(*Tex(g->frontColor), GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    TexImage(*Tex(g->backDepth), GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w, h, 1, GL_DEPTH_STENCIL,
             GL_UNSIGNED_INT_24_8, nullptr);
    g->defaultFb.color[0].tex = g->backColor;
    g->defaultFb.depth.tex    = g->backDepth;
    g->defaultFb.generation++;
}

// Vulkan unless SE_GFX=gl (or opengl), or no device can run the backend. Decided once.
bool Requested() {
    static const bool on = [] {
        const char* v = std::getenv("SE_GFX");
        if (v && (std::strcmp(v, "gl") == 0 || std::strcmp(v, "opengl") == 0)) return false;
        if (DeviceUsable()) return true;
        SE_LOG_WARN("[vkgl] running on OpenGL instead");
        return false;
    }();
    return on;
}

bool Install(GLFWwindow* window) {
    if (g) return true;
    g         = new Ctx();
    g->window = window;
    const char* val = std::getenv("SE_VK_VALIDATION");
    const bool  validation = val && val[0] == '1';
    bool ok = CreateInstance(validation) &&
              Check(glfwCreateWindowSurface(g->instance, window, nullptr, &g->surface), "glfwCreateWindowSurface") &&
              PickDevice() && CreateDevice() && CreateFrames() && CreateSwapchain();
    if (!ok) {
        Shutdown();
        return false;
    }
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    g->defaultFb.drawBuffers[0] = GL_BACK;
    g->defaultFb.readBuffer     = GL_BACK;
    BackbufferResize(static_cast<uint32_t>(std::max(w, 1)), static_cast<uint32_t>(std::max(h, 1)));
    g->st.viewport[2] = g->st.scissor[2] = w;
    g->st.viewport[3] = g->st.scissor[3] = h;
    g->vaos[0]        = std::make_unique<VertexArray>();
    if (const char* t = std::getenv("SE_VK_TRACE")) {
        g->traceOnRead = std::strcmp(t, "read") == 0;
        g->traceFrame  = std::strtoull(t, nullptr, 10);
    }
    if (const char* s = std::getenv("SE_VK_SKIP")) g->skipProgram = static_cast<GLuint>(std::strtoul(s, nullptr, 10));
    if (const char* s = std::getenv("SE_VK_PROFILE")) g->profile = s[0] == '1';
    StartQueue();
    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(&GetProc))) {
        SE_LOG_ERROR("[vkgl] glad refused the Vulkan backend's GL entry points");
        Shutdown();
        return false;
    }
    SE_LOG_WARN("[vkgl] GL calls run on Vulkan (SE_GFX=gl for OpenGL){}", validation ? ", validation on" : "");
    return true;
}

void SetSwapInterval(int interval) {
    if (!g) return;
    DrainQueue();
    if (interval != g->swapInterval) {
        g->swapInterval = interval;
        g->swapDirty    = true;
    }
}

void Present() {
    if (!g) return;
    int w = 0, h = 0;
    glfwGetFramebufferSize(g->window, &w, &h);
    // A new swapchain is made by the window's own thread: the driver may send the window messages.
    static int lastW = -1, lastH = -1;
    const bool same = w == lastW && h == lastH && !g->swapDirty;
    lastW = w, lastH = h;
    if (same && QueuePresent(w, h)) {
        ++se::gJoinFrame;
        return;
    }
    DrainQueue();
    PresentFrame(w, h, false, perf::FrameLog::Get().Frame());
    ++se::gJoinFrame;
}

namespace {
void BlitToWindow(VkCommandBuffer c, const Texture& src, VkImage image, VkExtent2D extent) {
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask     = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.dstStageMask     = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.dstAccessMask    = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.image            = image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers    = &ib;
    vkCmdPipelineBarrier2(c, &di);
    // The backbuffer holds GL's rows (bottom first); the window wants the top first.
    VkImageBlit bl{};
    bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.srcOffsets[0]  = {0, static_cast<int32_t>(src.height), 0};
    bl.srcOffsets[1]  = {static_cast<int32_t>(src.width), 0, 1};
    bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.dstOffsets[0]  = {0, 0, 0};
    bl.dstOffsets[1]  = {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), 1};
    vkCmdBlitImage(c, src.image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &bl, VK_FILTER_NEAREST);
    ib.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ib.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.dstStageMask  = VK_PIPELINE_STAGE_2_NONE;
    ib.dstAccessMask = 0;
    ib.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier2(c, &di);
    MarkWritten();
}

void DropWindow(Ctx::Other& o) {
    for (VkSemaphore s : o.done) vkDestroySemaphore(g->dev, s, nullptr);
    for (VkSemaphore s : o.acquired)
        if (s) vkDestroySemaphore(g->dev, s, nullptr);
    if (o.swapchain) vkDestroySwapchainKHR(g->dev, o.swapchain, nullptr);
    if (o.surface) vkDestroySurfaceKHR(g->instance, o.surface, nullptr);
}

bool RemakeSwapchain(GLFWwindow* window, Ctx::Other& o) {
    if (o.swapchain) vkDeviceWaitIdle(g->dev);
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkFormat       format;
    if (!NewSwapchain(window, o.surface, 0, o.swapchain, sc, format, o.extent) || !sc) return false;
    if (o.swapchain) vkDestroySwapchainKHR(g->dev, o.swapchain, nullptr);
    for (VkSemaphore s : o.done) vkDestroySemaphore(g->dev, s, nullptr);
    o.swapchain = sc;
    o.dirty     = false;
    SwapchainParts(sc, o.images, o.done);
    return true;
}
}  // namespace

void PresentTexture(GLFWwindow* window, unsigned texture) {
    if (!g) return;
    DrainQueue();
    EndScope();
    auto [it, fresh] = g->others.try_emplace(window);
    Ctx::Other& o    = it->second;
    if (fresh) {
        VkBool32 can = VK_FALSE;
        if (Check(glfwCreateWindowSurface(g->instance, window, nullptr, &o.surface), "glfwCreateWindowSurface"))
            vkGetPhysicalDeviceSurfaceSupportKHR(g->phys, g->queueFamily, o.surface, &can);
        o.usable = can;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : o.acquired) vkCreateSemaphore(g->dev, &si, nullptr, &s);
    }
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    Texture* src = Tex(texture);
    if (!o.usable || !src || w <= 0 || h <= 0) return;
    if (static_cast<uint32_t>(w) != o.extent.width || static_cast<uint32_t>(h) != o.extent.height) o.dirty = true;
    // (One semaphore a frame: this slot's last one was waited for before the frame began.)
    VkSemaphore acquired = o.acquired[g->frameIndex];
    uint32_t    idx      = 0;
    VkResult    r        = VK_ERROR_OUT_OF_DATE_KHR;
    for (int i = 0; i < 2 && r == VK_ERROR_OUT_OF_DATE_KHR; ++i) {
        if ((o.dirty || i) && !RemakeSwapchain(window, o)) return;
        r = vkAcquireNextImageKHR(g->dev, o.swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &idx);
    }
    if (r != VK_SUCCESS) o.dirty = true;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return;
    VkCommandBuffer c = Cmd();
    Barrier();
    BlitToWindow(c, *src, o.images[idx], o.extent);
    Submit(VK_NULL_HANDLE, acquired, o.done[idx]);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &o.done[idx];
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &o.swapchain;
    pi.pImageIndices      = &idx;
    if (vkQueuePresentKHR(g->queue, &pi) != VK_SUCCESS) o.dirty = true;
}

void ForgetWindow(GLFWwindow* window) {
    if (!g) return;
    auto it = g->others.find(window);
    if (it == g->others.end()) return;
    DrainQueue();
    vkDeviceWaitIdle(g->dev);
    DropWindow(it->second);
    g->others.erase(it);
}

// Loading takes chunks by the dozen. Kept, they fill the card, and what is drawn may then lie in the system's memory.
static void GiveBackRing(FrameRes& f) {
    for (size_t i = 0; i < f.ring.size(); ++i) f.ring[i].idle = i <= f.ringCur ? 0 : f.ring[i].idle + 1;
    while (!f.ring.empty() && f.ring.back().idle > kRingIdle) {
        MemoryGiven(f.ring.back().alloc);
        vmaDestroyBuffer(g->vma, f.ring.back().buf, f.ring.back().alloc);
        f.ring.pop_back();
    }
}

void PresentFrame(int w, int h, bool queued, uint32_t logged) {
    const auto presentStart = std::chrono::steady_clock::now();
    static int  presented    = 0;
    const auto  since        = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count(); };
    double      acquired = 0.0, submitted = 0.0, shown = 0.0;
    ++presented;
    EndScope();
    if (g->swapDirty || static_cast<uint32_t>(w) != g->swapExtent.width || static_cast<uint32_t>(h) != g->swapExtent.height) {
        if (queued) g->swapDirty = true;  // (the next Present makes it)
        else CreateSwapchain();
    }
    FrameRes& f      = Frame();
    uint32_t  idx    = 0;
    bool      have   = false;
    if (g->swapchain && g->swapExtent.width && g->swapExtent.height && !(queued && g->swapDirty)) {
        SE_FRAME_SCOPE("vk: acquire image");
        VkResult r = vkAcquireNextImageKHR(g->dev, g->swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &idx);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) have = true;
        if (r != VK_SUCCESS) g->swapDirty = true;
    }
    acquired = since();
    overdraw::FrameEnd();
    VkCommandBuffer c = Cmd();
    if (have) {
        Barrier();
        BlitToWindow(c, *Tex(g->backColor), g->swapImages[idx], g->swapExtent);
    }
    TallyFrameEnd();
    FrameTimestamp(true);
    Submit(f.fence, have ? f.acquired : VK_NULL_HANDLE, have ? g->swapDone[idx] : VK_NULL_HANDLE);
    f.submitted = true;
    submitted = since();
    f.logged    = logged;
    // Double buffering as GL has it: the picture just shown is GL_FRONT, the other one is drawn next.
    std::swap(g->backColor, g->frontColor);
    g->defaultFb.color[0].tex = g->backColor;
    g->defaultFb.generation++;
    if (have) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores    = &g->swapDone[idx];
        pi.swapchainCount     = 1;
        pi.pSwapchains        = &g->swapchain;
        pi.pImageIndices      = &idx;
        SE_FRAME_SCOPE("vk: queue present");
        VkResult r            = vkQueuePresentKHR(g->queue, &pi);
        if (r != VK_SUCCESS) g->swapDirty = true;
    }
    shown = since();
    // The next frame reuses the oldest slot: wait for its commands, then free what it held.
    g->frameIndex = (g->frameIndex + 1) % kFrames;
    if (g->tracing) {
        TraceFlush();
        Trace("end of frame %llu", static_cast<unsigned long long>(g->frameSerial));
    }
    ++g->frameSerial;
    PrintMemory();
    g->tracing = g->traceFrame && g->frameSerial == g->traceFrame;
    if (g->tracing) Trace("frame %llu (backbuffer t%u, front t%u)", static_cast<unsigned long long>(g->frameSerial), g->backColor, g->frontColor);
    FrameRes& n = Frame();
    if (n.submitted) {
        const auto t0 = std::chrono::steady_clock::now();
        vkWaitForFences(g->dev, 1, &n.fence, VK_TRUE, UINT64_MAX);
        const auto t1 = std::chrono::steady_clock::now();
        g->statWaitMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
        ++g->statWaitFrames;
        if (se::JoinFile()) std::fprintf(se::JoinFile(), "W,%d,%.3f,%.3f,%.3f,%.3f\n", presented, acquired, submitted - acquired, shown - submitted, since() - shown);
        n.join = presented + 1 - kFrames;
        perf::FrameLog::Get().CpuOf(n.logged, "vk: wait for the GPU", perf::FrameLog::Nanoseconds(t0), perf::FrameLog::Nanoseconds(t1));
        vkResetFences(g->dev, 1, &n.fence);
        n.submitted = false;
        FrameTimeCollect(n);
    }
    FrameBegin();
    TallyCollect(n);
    overdraw::Collect(g->frameIndex, n.logged);
    for (auto& fn : n.deletes) fn();
    n.deletes.clear();
    vkResetCommandPool(g->dev, n.pool, 0);
    n.cmdUsed = 0;
    GiveBackRing(n);
    for (RingChunk& rc : n.ring) rc.used = 0;
    n.ringCur = 0;
    for (VkDescriptorPool p : n.descPools) vkResetDescriptorPool(g->dev, p, 0);
    n.descPoolCur = 0;
    n.sets.clear();
    if (w > 0 && h > 0) BackbufferResize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    FrameTimestamp(false);
    PromoteStableBuffers();
    overdraw::FrameBegin(static_cast<uint32_t>(std::max(w, 0)), static_cast<uint32_t>(std::max(h, 0)));
    AddPresentTime(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count());
}

namespace {
// After shutdown glad points here: GL calls made while the engine tears down do nothing.
const GLubyte* APIENTRY DeadGetString(GLenum) { return reinterpret_cast<const GLubyte*>("4.6.0 vkgl (shut down)"); }
uintptr_t APIENTRY      DeadCall() { return 0; }
void*                   DeadProc(const char* name) {
    return std::strcmp(name, "glGetString") == 0 ? reinterpret_cast<void*>(&DeadGetString) : reinterpret_cast<void*>(&DeadCall);
}
}  // namespace

void Shutdown() {
    if (!g) return;
    StopQueue();
    PrintShaderStats();
    PrintProgramStatistics();
    PrintFrameStats();
    PrintCallStats();
    PrintDrawSections();
    if (g->dev) {
        if (g->cmd) Flush(true);
        vkDeviceWaitIdle(g->dev);
        overdraw::Release();
        DestroyAll();
        for (FrameRes& f : g->frames) {
            for (auto& fn : f.deletes) fn();
            f.deletes.clear();
            for (RingChunk& rc : f.ring) vmaDestroyBuffer(g->vma, rc.buf, rc.alloc);
            for (VkDescriptorPool p : f.descPools) vkDestroyDescriptorPool(g->dev, p, nullptr);
            if (f.pool) vkDestroyCommandPool(g->dev, f.pool, nullptr);
            if (f.fence) vkDestroyFence(g->dev, f.fence, nullptr);
            if (f.acquired) vkDestroySemaphore(g->dev, f.acquired, nullptr);
        }
        for (auto& [k, s] : g->samplers) vkDestroySampler(g->dev, s, nullptr);
        for (VkQueryPool p : g->queryPools)
            if (p) vkDestroyQueryPool(g->dev, p, nullptr);
        if (g->passPool) vkDestroyQueryPool(g->dev, g->passPool, nullptr);
        if (g->zeroBuf) vmaDestroyBuffer(g->vma, g->zeroBuf, g->zeroAlloc);
        if (g->flushFence) vkDestroyFence(g->dev, g->flushFence, nullptr);
        for (auto& [window, o] : g->others) DropWindow(o);
        g->others.clear();
        DestroySwapchainParts();
        if (g->swapchain) vkDestroySwapchainKHR(g->dev, g->swapchain, nullptr);
        if (g->vma) vmaDestroyAllocator(g->vma);
        vkDestroyDevice(g->dev, nullptr);
    }
    if (g->surface) vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
    if (g->messenger) {
        auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g->instance, "vkDestroyDebugUtilsMessengerEXT");
        if (destroy) destroy(g->instance, g->messenger, nullptr);
    }
    if (g->instance) vkDestroyInstance(g->instance, nullptr);
    delete g;
    g = nullptr;
    gladLoadGLLoader(reinterpret_cast<GLADloadproc>(&DeadProc));
}

}  // namespace se::vkgl

#endif
