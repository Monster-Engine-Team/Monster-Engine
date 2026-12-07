// The one translation unit with VMA's implementation (the header is RmlUi's copy, 3.0.1).
#if SE_HAS_VULKAN
#include <vulkan/vulkan.h>
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#pragma warning(push, 0)
#include <RmlUi_Vulkan/vk_mem_alloc.h>
#pragma warning(pop)
#endif
