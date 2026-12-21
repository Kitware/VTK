// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file QVTKWebGPUVulkan.h
 * @brief The part of the Vulkan C API that QVTKWebGPUWidget uses to allocate shareable memory.
 *
 * On Linux, QVTKWebGPUWidget allocates the memory it shares between Dawn and OpenGL with Vulkan,
 * loaded at run time, as Dawn itself does, so that building VTK needs no Vulkan headers. These
 * declarations match `vulkan_core.h`, whose core types and values do not change, and live in their
 * own namespace so that they cannot clash with it; the two that are macros there have other
 * names here. Only what the widget uses is declared.
 * `VkPhysicalDeviceProperties` is left opaque but for its first fields.
 *
 * This is a private header of the module; it is not installed.
 */

#ifndef QVTKWebGPUVulkan_h
#define QVTKWebGPUVulkan_h

#include <cstdint>

namespace QVTKVulkan
{
typedef struct VkInstance_T* VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T* VkDevice;
typedef std::uint64_t VkImage;
typedef std::uint64_t VkDeviceMemory;
typedef std::uint64_t VkBuffer;
typedef std::uint64_t VkDeviceSize;
typedef std::uint32_t VkFlags;
typedef std::uint32_t VkBool32;
typedef std::int32_t VkResult;
typedef std::int32_t VkStructureType;

constexpr VkResult VK_SUCCESS = 0;
constexpr std::uint32_t VulkanApiVersion1_1 = (1u << 22) | (1u << 12);
constexpr std::uint32_t VulkanUUIDSize = 16;

constexpr VkStructureType VK_STRUCTURE_TYPE_APPLICATION_INFO = 0;
constexpr VkStructureType VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1;
constexpr VkStructureType VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO = 2;
constexpr VkStructureType VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO = 3;
constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5;
constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14;
constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 = 1000059001;
constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES = 1000071004;
constexpr VkStructureType VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO = 1000072001;
constexpr VkStructureType VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO = 1000072002;
constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR = 1000074002;
constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 1000127001;

constexpr std::int32_t VK_IMAGE_TYPE_2D = 1;
constexpr std::int32_t VK_FORMAT_R8G8B8A8_UNORM = 37;
constexpr std::int32_t VK_SAMPLE_COUNT_1_BIT = 1;
constexpr std::int32_t VK_IMAGE_TILING_OPTIMAL = 0;
constexpr std::int32_t VK_SHARING_MODE_EXCLUSIVE = 0;
constexpr std::int32_t VK_IMAGE_LAYOUT_UNDEFINED = 0;
constexpr std::int32_t VK_IMAGE_LAYOUT_GENERAL = 1;
constexpr std::int32_t VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2;
constexpr std::int32_t VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5;
constexpr std::int32_t VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6;
constexpr std::int32_t VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;
constexpr VkFlags VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x1;
constexpr VkFlags VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x2;
constexpr VkFlags VK_IMAGE_USAGE_SAMPLED_BIT = 0x4;
constexpr VkFlags VK_IMAGE_USAGE_STORAGE_BIT = 0x8;
constexpr VkFlags VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x10;
constexpr VkFlags VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT = 0x80;
constexpr VkFlags VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT = 0x8;
constexpr VkFlags VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT = 0x2;
constexpr VkFlags VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 0x1;
constexpr VkFlags VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT = 0x1;

struct VkApplicationInfo
{
  VkStructureType sType;
  const void* pNext;
  const char* pApplicationName;
  std::uint32_t applicationVersion;
  const char* pEngineName;
  std::uint32_t engineVersion;
  std::uint32_t apiVersion;
};

struct VkInstanceCreateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags flags;
  const VkApplicationInfo* pApplicationInfo;
  std::uint32_t enabledLayerCount;
  const char* const* ppEnabledLayerNames;
  std::uint32_t enabledExtensionCount;
  const char* const* ppEnabledExtensionNames;
};

struct VkDeviceQueueCreateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags flags;
  std::uint32_t queueFamilyIndex;
  std::uint32_t queueCount;
  const float* pQueuePriorities;
};

struct VkDeviceCreateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags flags;
  std::uint32_t queueCreateInfoCount;
  const VkDeviceQueueCreateInfo* pQueueCreateInfos;
  std::uint32_t enabledLayerCount;
  const char* const* ppEnabledLayerNames;
  std::uint32_t enabledExtensionCount;
  const char* const* ppEnabledExtensionNames;
  const void* pEnabledFeatures;
};

// Only the first fields; the struct is 824 bytes.
struct alignas(8) VkPhysicalDeviceProperties
{
  std::uint32_t apiVersion;
  std::uint32_t driverVersion;
  std::uint32_t vendorID;
  std::uint32_t deviceID;
  unsigned char rest[824 - 16];
};

struct VkPhysicalDeviceProperties2
{
  VkStructureType sType;
  void* pNext;
  VkPhysicalDeviceProperties properties;
};

struct VkPhysicalDeviceIDProperties
{
  VkStructureType sType;
  void* pNext;
  std::uint8_t deviceUUID[VulkanUUIDSize];
  std::uint8_t driverUUID[VulkanUUIDSize];
  std::uint8_t deviceLUID[8];
  std::uint32_t deviceNodeMask;
  VkBool32 deviceLUIDValid;
};

struct VkMemoryType
{
  VkFlags propertyFlags;
  std::uint32_t heapIndex;
};

struct VkMemoryHeap
{
  VkDeviceSize size;
  VkFlags flags;
};

struct VkPhysicalDeviceMemoryProperties
{
  std::uint32_t memoryTypeCount;
  VkMemoryType memoryTypes[32];
  std::uint32_t memoryHeapCount;
  VkMemoryHeap memoryHeaps[16];
};

struct VkFormatProperties
{
  VkFlags linearTilingFeatures;
  VkFlags optimalTilingFeatures;
  VkFlags bufferFeatures;
};

struct VkExtent3D
{
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t depth;
};

struct VkImageCreateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags flags;
  std::int32_t imageType;
  std::int32_t format;
  VkExtent3D extent;
  std::uint32_t mipLevels;
  std::uint32_t arrayLayers;
  std::int32_t samples;
  std::int32_t tiling;
  VkFlags usage;
  std::int32_t sharingMode;
  std::uint32_t queueFamilyIndexCount;
  const std::uint32_t* pQueueFamilyIndices;
  std::int32_t initialLayout;
};

struct VkExternalMemoryImageCreateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags handleTypes;
};

struct VkMemoryRequirements
{
  VkDeviceSize size;
  VkDeviceSize alignment;
  std::uint32_t memoryTypeBits;
};

struct VkMemoryAllocateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkDeviceSize allocationSize;
  std::uint32_t memoryTypeIndex;
};

struct VkExportMemoryAllocateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkFlags handleTypes;
};

struct VkMemoryDedicatedAllocateInfo
{
  VkStructureType sType;
  const void* pNext;
  VkImage image;
  VkBuffer buffer;
};

struct VkMemoryGetFdInfoKHR
{
  VkStructureType sType;
  const void* pNext;
  VkDeviceMemory memory;
  VkFlags handleType;
};

typedef void (*PFN_vkVoidFunction)();
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef PFN_vkVoidFunction (*PFN_vkGetDeviceProcAddr)(VkDevice, const char*);
typedef VkResult (*PFN_vkCreateInstance)(const VkInstanceCreateInfo*, const void*, VkInstance*);
typedef void (*PFN_vkDestroyInstance)(VkInstance, const void*);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(VkInstance, std::uint32_t*, VkPhysicalDevice*);
typedef void (*PFN_vkGetPhysicalDeviceProperties2)(VkPhysicalDevice, VkPhysicalDeviceProperties2*);
typedef void (*PFN_vkGetPhysicalDeviceMemoryProperties)(
  VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
typedef void (*PFN_vkGetPhysicalDeviceFormatProperties)(
  VkPhysicalDevice, std::int32_t, VkFormatProperties*);
typedef VkResult (*PFN_vkCreateDevice)(
  VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*);
typedef void (*PFN_vkDestroyDevice)(VkDevice, const void*);
typedef VkResult (*PFN_vkCreateImage)(VkDevice, const VkImageCreateInfo*, const void*, VkImage*);
typedef void (*PFN_vkDestroyImage)(VkDevice, VkImage, const void*);
typedef void (*PFN_vkGetImageMemoryRequirements)(VkDevice, VkImage, VkMemoryRequirements*);
typedef VkResult (*PFN_vkAllocateMemory)(
  VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*);
typedef void (*PFN_vkFreeMemory)(VkDevice, VkDeviceMemory, const void*);
typedef VkResult (*PFN_vkGetMemoryFdKHR)(VkDevice, const VkMemoryGetFdInfoKHR*, int*);
}

#endif
// VTK-HeaderTest-Exclude: QVTKWebGPUVulkan.h
