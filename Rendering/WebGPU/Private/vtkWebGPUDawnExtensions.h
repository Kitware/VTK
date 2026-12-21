// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file vtkWebGPUDawnExtensions.h
 * @brief Dawn's WebGPU extensions that VTK uses, which upstream webgpu-headers does not declare.
 *
 * Declared only with `VTK_USE_DAWN_WEBGPU`, through vtkWebGPUImplExtensions.h. Each declaration
 * must match Dawn's exactly, and Dawn changes them between releases: it renumbers its features
 * when it removes one, for instance. Configuring VTK with `VTK_USE_DAWN_WEBGPU` therefore compiles
 * vtkWebGPUDawnExtensionsCheck.cxx, which compares every value and layout here with Dawn's own
 * `dawn/webgpu.h`, and fails when one differs. At run time, the Dawn that VTK loads must be the
 * one it was configured with: Dawn reports no version that VTK could check, and another release
 * can give the same values to other features.
 *
 * This header includes no WebGPU header, so that the check can compile it next to Dawn's; include
 * the WebGPU C API first.
 *
 * This is a private implementation header; it is not installed.
 */

#ifndef vtkWebGPUDawnExtensions_h
#define vtkWebGPUDawnExtensions_h

#include <stddef.h> // for size_t
#include <stdint.h> // for int32_t, uint32_t, uint64_t

// Reports the adapter's power preference. Chained onto WGPUAdapterInfo by Dawn.
#define VTK_WGPUSType_DawnAdapterPropertiesPowerPreference ((WGPUSType)0x00050008)

typedef struct VTKWGPUDawnAdapterPropertiesPowerPreference
{
  WGPUChainedStruct chain;
  WGPUPowerPreference powerPreference;
} VTKWGPUDawnAdapterPropertiesPowerPreference;

#define VTK_WGPU_DAWN_ADAPTER_PROPERTIES_POWER_PREFERENCE_INIT                                     \
  VTKWGPUDawnAdapterPropertiesPowerPreference                                                      \
  {                                                                                                \
    /*.chain=*/{ /*.next=*/nullptr,                                                                \
      /*.sType=*/VTK_WGPUSType_DawnAdapterPropertiesPowerPreference },                             \
      /*.powerPreference=*/WGPUPowerPreference_Undefined                                           \
  }

// Shared texture memory: textures whose memory another graphics API allocated, such as a macOS
// IOSurface, a DXGI shared handle or a Vulkan allocation exported as a file descriptor. Used by
// vtkWebGPUSharedTexture.
#define VTK_WGPUFeatureName_SharedTextureMemoryOpaqueFD ((WGPUFeatureName)0x00050020)
#define VTK_WGPUFeatureName_SharedTextureMemoryDXGISharedHandle ((WGPUFeatureName)0x00050022)
#define VTK_WGPUFeatureName_SharedTextureMemoryIOSurface ((WGPUFeatureName)0x00050024)
#define VTK_WGPUFeatureName_SharedFenceVkSemaphoreOpaqueFD ((WGPUFeatureName)0x00050026)
#define VTK_WGPUFeatureName_SharedFenceMTLSharedEvent ((WGPUFeatureName)0x0005002A)
#define VTK_WGPUSType_SharedTextureMemoryOpaqueFDDescriptor ((WGPUSType)0x0005001F)
#define VTK_WGPUSType_SharedTextureMemoryDXGISharedHandleDescriptor ((WGPUSType)0x00050021)
#define VTK_WGPUSType_SharedTextureMemoryIOSurfaceDescriptor ((WGPUSType)0x00050023)
#define VTK_WGPUSType_SharedTextureMemoryVkImageLayoutBeginState ((WGPUSType)0x00050027)
#define VTK_WGPUSType_SharedTextureMemoryVkImageLayoutEndState ((WGPUSType)0x00050028)
#define VTK_WGPUSType_SharedFenceVkSemaphoreOpaqueFDExportInfo ((WGPUSType)0x0005002B)
#define VTK_WGPUSharedFenceType_VkSemaphoreOpaqueFD 0x00000001

typedef struct VTKWGPUSharedTextureMemoryImpl* VTKWGPUSharedTextureMemory;
typedef struct VTKWGPUSharedFenceImpl* VTKWGPUSharedFence;

typedef struct VTKWGPUSharedTextureMemoryDescriptor
{
  WGPUChainedStruct* nextInChain;
  WGPUStringView label;
} VTKWGPUSharedTextureMemoryDescriptor;

// Chained onto VTKWGPUSharedTextureMemoryDescriptor.
typedef struct VTKWGPUSharedTextureMemoryIOSurfaceDescriptor
{
  WGPUChainedStruct chain;
  void* ioSurface;
  WGPUBool allowStorageBinding;
} VTKWGPUSharedTextureMemoryIOSurfaceDescriptor;

// Chained onto VTKWGPUSharedTextureMemoryDescriptor. `handle` is a Windows NT HANDLE.
typedef struct VTKWGPUSharedTextureMemoryDXGISharedHandleDescriptor
{
  WGPUChainedStruct chain;
  void* handle;
  WGPUBool useKeyedMutex;
} VTKWGPUSharedTextureMemoryDXGISharedHandleDescriptor;

// Chained onto VTKWGPUSharedTextureMemoryDescriptor. `vkImageCreateInfo` points to the
// VkImageCreateInfo the memory was allocated for. Dawn duplicates `memoryFD`.
typedef struct VTKWGPUSharedTextureMemoryOpaqueFDDescriptor
{
  WGPUChainedStruct chain;
  void const* vkImageCreateInfo;
  int memoryFD;
  uint32_t memoryTypeIndex;
  uint64_t allocationSize;
  WGPUBool dedicatedAllocation;
} VTKWGPUSharedTextureMemoryOpaqueFDDescriptor;

// Chained onto the begin access descriptor and the end access state of memory imported from a
// file descriptor; the layouts are VkImageLayout values.
typedef struct VTKWGPUSharedTextureMemoryVkImageLayoutBeginState
{
  WGPUChainedStruct chain;
  int32_t oldLayout;
  int32_t newLayout;
} VTKWGPUSharedTextureMemoryVkImageLayoutBeginState;

typedef struct VTKWGPUSharedTextureMemoryVkImageLayoutEndState
{
  WGPUChainedStruct chain;
  int32_t oldLayout;
  int32_t newLayout;
} VTKWGPUSharedTextureMemoryVkImageLayoutEndState;

typedef struct VTKWGPUSharedFenceExportInfo
{
  WGPUChainedStruct* nextInChain;
  int32_t type; // a WGPUSharedFenceType value
} VTKWGPUSharedFenceExportInfo;

// Chained onto VTKWGPUSharedFenceExportInfo. The fence owns `handle`.
typedef struct VTKWGPUSharedFenceVkSemaphoreOpaqueFDExportInfo
{
  WGPUChainedStruct chain;
  int handle;
} VTKWGPUSharedFenceVkSemaphoreOpaqueFDExportInfo;

typedef struct VTKWGPUSharedTextureMemoryBeginAccessDescriptor
{
  WGPUChainedStruct* nextInChain;
  WGPUBool concurrentRead;
  WGPUBool initialized;
  size_t fenceCount;
  VTKWGPUSharedFence const* fences;
  size_t signaledValueCount;
  uint64_t const* signaledValues;
} VTKWGPUSharedTextureMemoryBeginAccessDescriptor;

typedef struct VTKWGPUSharedTextureMemoryEndAccessState
{
  WGPUChainedStruct* nextInChain;
  WGPUBool initialized;
  size_t fenceCount;
  VTKWGPUSharedFence const* fences;
  size_t signaledValueCount;
  uint64_t const* signaledValues;
} VTKWGPUSharedTextureMemoryEndAccessState;

// Not part of the proc dispatch table; resolve them by name from the loaded library.
typedef VTKWGPUSharedTextureMemory (*VTKWGPUProcDeviceImportSharedTextureMemory)(
  WGPUDevice device, VTKWGPUSharedTextureMemoryDescriptor const* descriptor);
typedef WGPUTexture (*VTKWGPUProcSharedTextureMemoryCreateTexture)(
  VTKWGPUSharedTextureMemory sharedTextureMemory, WGPUTextureDescriptor const* descriptor);
typedef WGPUStatus (*VTKWGPUProcSharedTextureMemoryBeginAccess)(
  VTKWGPUSharedTextureMemory sharedTextureMemory, WGPUTexture texture,
  VTKWGPUSharedTextureMemoryBeginAccessDescriptor const* descriptor);
typedef WGPUStatus (*VTKWGPUProcSharedTextureMemoryEndAccess)(
  VTKWGPUSharedTextureMemory sharedTextureMemory, WGPUTexture texture,
  VTKWGPUSharedTextureMemoryEndAccessState* descriptor);
typedef void (*VTKWGPUProcSharedTextureMemoryEndAccessStateFreeMembers)(
  VTKWGPUSharedTextureMemoryEndAccessState state);
typedef void (*VTKWGPUProcSharedTextureMemoryRelease)(
  VTKWGPUSharedTextureMemory sharedTextureMemory);
typedef void (*VTKWGPUProcSharedFenceExportInfo)(
  VTKWGPUSharedFence sharedFence, VTKWGPUSharedFenceExportInfo* info);

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUDawnExtensions.h
