// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class QVTKVulkan::VulkanAllocator
 * @brief Allocates GPU memory that Dawn and OpenGL can both import, with Vulkan.
 *
 * On Linux, QVTKWebGPUWidget shares each frame between Dawn, which runs on Vulkan, and Qt's
 * OpenGL context through memory that this class allocates on their GPU and exports as an opaque
 * file descriptor. Vulkan is loaded at run time (libvulkan.so.1), as Dawn itself loads it.
 *
 * This is a private header of the module; it is not installed.
 */

#ifndef QVTKWebGPUVulkanAllocator_h
#define QVTKWebGPUVulkanAllocator_h

#include "QVTKWebGPUVulkan.h"

#include <dlfcn.h>

#include <cstdint>
#include <cstring>
#include <vector>

// In the namespace of the Vulkan declarations, which Qt's own placeholders for Vulkan types would
// otherwise make ambiguous.
namespace QVTKVulkan
{
// A Vulkan device on the GPU that both Dawn and OpenGL use, to allocate memory they can import.
class VulkanAllocator
{
public:
  ~VulkanAllocator()
  {
    if (this->Device != nullptr)
    {
      this->vkDestroyDevice(this->Device, nullptr);
    }
    this->destroyInstance();
  }

  bool isReady() const { return this->Device != nullptr; }

  // Create a device on the physical device that has the given IDs and, unless `deviceUUIDs` is
  // empty, one of `deviceUUIDs` and a driver with `driverUUID`. Returns false when there is none,
  // or Vulkan is missing.
  bool createDevice(std::uint32_t vendorID, std::uint32_t deviceID,
    const std::vector<std::vector<std::uint8_t>>& deviceUUIDs = {},
    const std::vector<std::uint8_t>& driverUUID = {})
  {
    if (!this->createInstance())
    {
      return false;
    }
    std::uint32_t count = 0;
    this->vkEnumeratePhysicalDevices(this->Instance, &count, nullptr);
    std::vector<VkPhysicalDevice> physicalDevices(count);
    if (count == 0 ||
      this->vkEnumeratePhysicalDevices(this->Instance, &count, physicalDevices.data()) !=
        VK_SUCCESS)
    {
      return false;
    }
    for (VkPhysicalDevice physicalDevice : physicalDevices)
    {
      VkPhysicalDeviceIDProperties ids = {};
      ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
      VkPhysicalDeviceProperties2 properties = {};
      properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
      properties.pNext = &ids;
      this->vkGetPhysicalDeviceProperties2(physicalDevice, &properties);
      bool sameDevice = deviceUUIDs.empty();
      for (const auto& uuid : deviceUUIDs)
      {
        sameDevice = sameDevice ||
          (uuid.size() == VulkanUUIDSize &&
            std::memcmp(uuid.data(), ids.deviceUUID, VulkanUUIDSize) == 0);
      }
      const bool sameDriver = deviceUUIDs.empty() ||
        (driverUUID.size() == VulkanUUIDSize &&
          std::memcmp(driverUUID.data(), ids.driverUUID, VulkanUUIDSize) == 0);
      if (sameDevice && sameDriver && properties.properties.vendorID == vendorID &&
        properties.properties.deviceID == deviceID)
      {
        return this->createLogicalDevice(physicalDevice);
      }
    }
    return false;
  }

  struct Image
  {
    VkImageCreateInfo CreateInfo = {};
    VkExternalMemoryImageCreateInfo ExternalInfo = {};
    VkImage Handle = 0;
    VkDeviceMemory Memory = 0;
    VkDeviceSize Size = 0;
    std::uint32_t MemoryTypeIndex = 0;
  };

  // Allocate exportable memory dedicated to an image of the render window's format and the given
  // size, and export it. `image` must stay where it is, as its create info points into it. Returns
  // the file descriptor, or -1.
  int allocate(int width, int height, Image& image)
  {
    image.ExternalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    image.ExternalInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkImageCreateInfo& info = image.CreateInfo;
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.pNext = &image.ExternalInfo;
    // Dawn views the image as RGBA8Unorm or RGBA8UnormSrgb.
    info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = { static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1 };
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    // An image that aliases an OpenGL texture must have every usage its format supports
    // (EXT_external_objects, issue 13). RGBA8 supports all of these but storage everywhere.
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    if ((this->FormatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0)
    {
      info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (this->vkCreateImage(this->Device, &info, nullptr, &image.Handle) != VK_SUCCESS)
    {
      image.Handle = 0;
      return -1;
    }
    VkMemoryRequirements requirements = {};
    this->vkGetImageMemoryRequirements(this->Device, image.Handle, &requirements);
    std::uint32_t typeIndex = 0;
    while (typeIndex < this->MemoryProperties.memoryTypeCount &&
      !((requirements.memoryTypeBits & (1u << typeIndex)) != 0 &&
        (this->MemoryProperties.memoryTypes[typeIndex].propertyFlags &
          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0))
    {
      ++typeIndex;
    }
    if (typeIndex == this->MemoryProperties.memoryTypeCount)
    {
      this->free(image);
      return -1;
    }
    VkMemoryDedicatedAllocateInfo dedicated = {};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = image.Handle;
    VkExportMemoryAllocateInfo exportInfo = {};
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    exportInfo.pNext = &dedicated;
    exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkMemoryAllocateInfo allocateInfo = {};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.pNext = &exportInfo;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = typeIndex;
    if (this->vkAllocateMemory(this->Device, &allocateInfo, nullptr, &image.Memory) != VK_SUCCESS)
    {
      image.Memory = 0;
      this->free(image);
      return -1;
    }
    image.Size = requirements.size;
    image.MemoryTypeIndex = typeIndex;
    VkMemoryGetFdInfoKHR fdInfo = {};
    fdInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    fdInfo.memory = image.Memory;
    fdInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    int fd = -1;
    if (this->vkGetMemoryFdKHR(this->Device, &fdInfo, &fd) != VK_SUCCESS)
    {
      this->free(image);
      return -1;
    }
    return fd;
  }

  // Free what allocate() created. Exported memory stays while a file descriptor or an import
  // refers to it.
  void free(Image& image)
  {
    if (image.Handle != 0)
    {
      this->vkDestroyImage(this->Device, image.Handle, nullptr);
    }
    if (image.Memory != 0)
    {
      this->vkFreeMemory(this->Device, image.Memory, nullptr);
    }
    image = Image();
  }

private:
  template <typename T>
  bool getInstanceProc(T& function, const char* name)
  {
    function = reinterpret_cast<T>(this->vkGetInstanceProcAddr(this->Instance, name));
    return function != nullptr;
  }

  template <typename T>
  bool getDeviceProc(T& function, const char* name)
  {
    function = reinterpret_cast<T>(this->vkGetDeviceProcAddr(this->Device, name));
    return function != nullptr;
  }

  bool createInstance()
  {
    if (this->Instance != nullptr)
    {
      return true;
    }
    if (!this->createInstanceOnce())
    {
      // Leave nothing half made for a later attempt.
      this->destroyInstance();
      return false;
    }
    return true;
  }

  void destroyInstance()
  {
    if (this->Instance != nullptr && this->vkDestroyInstance != nullptr)
    {
      this->vkDestroyInstance(this->Instance, nullptr);
    }
    this->Instance = nullptr;
    this->vkDestroyInstance = nullptr;
    if (this->Library != nullptr)
    {
      ::dlclose(this->Library);
    }
    this->Library = nullptr;
  }

  bool createInstanceOnce()
  {
    this->Library = ::dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (this->Library == nullptr)
    {
      return false;
    }
    this->vkGetInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(this->Library, "vkGetInstanceProcAddr"));
    if (this->vkGetInstanceProcAddr == nullptr ||
      !this->getInstanceProc(this->vkCreateInstance, "vkCreateInstance"))
    {
      return false;
    }
    VkApplicationInfo application = {};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "QVTKWebGPUWidget";
    application.apiVersion = VulkanApiVersion1_1;
    VkInstanceCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &application;
    if (this->vkCreateInstance(&info, nullptr, &this->Instance) != VK_SUCCESS)
    {
      this->Instance = nullptr;
      return false;
    }
    // Resolve vkDestroyInstance first, so that a failure below can destroy the instance.
    return this->getInstanceProc(this->vkDestroyInstance, "vkDestroyInstance") &&
      this->getInstanceProc(this->vkEnumeratePhysicalDevices, "vkEnumeratePhysicalDevices") &&
      this->getInstanceProc(
        this->vkGetPhysicalDeviceProperties2, "vkGetPhysicalDeviceProperties2") &&
      this->getInstanceProc(
        this->vkGetPhysicalDeviceMemoryProperties, "vkGetPhysicalDeviceMemoryProperties") &&
      this->getInstanceProc(
        this->vkGetPhysicalDeviceFormatProperties, "vkGetPhysicalDeviceFormatProperties") &&
      this->getInstanceProc(this->vkCreateDevice, "vkCreateDevice") &&
      this->getInstanceProc(this->vkGetDeviceProcAddr, "vkGetDeviceProcAddr");
  }

  bool createLogicalDevice(VkPhysicalDevice physicalDevice)
  {
    // The device never submits work; it only needs a queue to exist.
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {};
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = 0;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* extensions[] = { "VK_KHR_external_memory_fd" };
    VkDeviceCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = extensions;
    if (this->vkCreateDevice(physicalDevice, &info, nullptr, &this->Device) != VK_SUCCESS)
    {
      this->Device = nullptr;
      return false;
    }
    this->vkGetPhysicalDeviceMemoryProperties(physicalDevice, &this->MemoryProperties);
    this->vkGetPhysicalDeviceFormatProperties(
      physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &this->FormatProperties);
    if (!this->getDeviceProc(this->vkDestroyDevice, "vkDestroyDevice") ||
      !this->getDeviceProc(this->vkCreateImage, "vkCreateImage") ||
      !this->getDeviceProc(this->vkDestroyImage, "vkDestroyImage") ||
      !this->getDeviceProc(this->vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements") ||
      !this->getDeviceProc(this->vkAllocateMemory, "vkAllocateMemory") ||
      !this->getDeviceProc(this->vkFreeMemory, "vkFreeMemory") ||
      !this->getDeviceProc(this->vkGetMemoryFdKHR, "vkGetMemoryFdKHR"))
    {
      if (this->vkDestroyDevice != nullptr)
      {
        this->vkDestroyDevice(this->Device, nullptr);
      }
      this->Device = nullptr;
      return false;
    }
    return true;
  }

  void* Library = nullptr;
  VkInstance Instance = nullptr;
  VkDevice Device = nullptr;
  VkPhysicalDeviceMemoryProperties MemoryProperties = {};
  VkFormatProperties FormatProperties = {};
  PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
  PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = nullptr;
  PFN_vkCreateInstance vkCreateInstance = nullptr;
  PFN_vkDestroyInstance vkDestroyInstance = nullptr;
  PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices = nullptr;
  PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2 = nullptr;
  PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = nullptr;
  PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = nullptr;
  PFN_vkCreateDevice vkCreateDevice = nullptr;
  PFN_vkDestroyDevice vkDestroyDevice = nullptr;
  PFN_vkCreateImage vkCreateImage = nullptr;
  PFN_vkDestroyImage vkDestroyImage = nullptr;
  PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
  PFN_vkAllocateMemory vkAllocateMemory = nullptr;
  PFN_vkFreeMemory vkFreeMemory = nullptr;
  PFN_vkGetMemoryFdKHR vkGetMemoryFdKHR = nullptr;
};
}

#endif
// VTK-HeaderTest-Exclude: QVTKWebGPUVulkanAllocator.h
