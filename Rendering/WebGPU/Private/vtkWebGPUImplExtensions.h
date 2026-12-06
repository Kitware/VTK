// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file vtkWebGPUImplExtensions.h
 * @brief Implementation-specific WebGPU structs that upstream webgpu-headers does not declare.
 *
 * VTK compiles against the upstream webgpu-headers C API, which by design only
 * covers the standard surface. Implementations extend it through `nextInChain`
 * using `WGPUSType` values from blocks upstream reserves for them (Emscripten
 * gets 0x0004xxxx, Dawn 0x0005xxxx). The few extensions VTK uses are declared
 * here rather than by pulling in an implementation's own copy of `webgpu.h`,
 * which would redefine the whole standard API.
 *
 * Each declaration must match the implementation's layout exactly; both are
 * plain `WGPUChainedStruct` extensions and have been stable across releases.
 *
 * This is a private implementation header; it is not installed.
 */

#ifndef vtkWebGPUImplExtensions_h
#define vtkWebGPUImplExtensions_h

#include "vtk_wgpu.h" // for the WebGPU C API

#ifdef __EMSCRIPTEN__
// Selects the HTML canvas a surface renders into. Provided by emdawnwebgpu.
#define VTK_WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector ((WGPUSType)0x00040000)

typedef struct VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector
{
  WGPUChainedStruct chain;
  WGPUStringView selector;
} VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector;

#define VTK_WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT                               \
  VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector                                                 \
  {                                                                                                \
    /*.chain=*/{ /*.next=*/nullptr,                                                                \
      /*.sType=*/VTK_WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector },                        \
      /*.selector=*/WGPUStringView                                                                 \
    {                                                                                              \
      nullptr, WGPU_STRLEN                                                                         \
    }                                                                                              \
  }
#endif // __EMSCRIPTEN__

#if VTK_USE_DAWN_WEBGPU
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
#endif // VTK_USE_DAWN_WEBGPU

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUImplExtensions.h
