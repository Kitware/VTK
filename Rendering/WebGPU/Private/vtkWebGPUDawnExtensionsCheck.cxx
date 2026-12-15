// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Compiled when VTK is configured with VTK_USE_DAWN_WEBGPU, against the Dawn found then. Compares
// every value and layout that vtkWebGPUDawnExtensions.h declares with Dawn's own declaration; the
// configuration fails when one differs. Not part of the module.

#include <dawn/webgpu.h>

#include "vtkWebGPUDawnExtensions.h"

#include <cstddef>
#include <cstdint>

#define VTK_CHECK_VALUE(name)                                                                      \
  static_assert(static_cast<uint64_t>(VTK_##name) == static_cast<uint64_t>(name),                  \
    "VTK_" #name " differs from Dawn's " #name)

#define VTK_CHECK_SIZE(type)                                                                       \
  static_assert(                                                                                   \
    sizeof(VTK##type) == sizeof(type), "VTK" #type " differs in size from Dawn's " #type)

#define VTK_CHECK_MEMBER(type, member)                                                             \
  static_assert(offsetof(VTK##type, member) == offsetof(type, member),                             \
    "VTK" #type "::" #member " is not where Dawn's " #type "::" #member " is")

VTK_CHECK_VALUE(WGPUFeatureName_SharedTextureMemoryOpaqueFD);
VTK_CHECK_VALUE(WGPUFeatureName_SharedTextureMemoryDXGISharedHandle);
VTK_CHECK_VALUE(WGPUFeatureName_SharedTextureMemoryIOSurface);
VTK_CHECK_VALUE(WGPUFeatureName_SharedFenceVkSemaphoreOpaqueFD);
VTK_CHECK_VALUE(WGPUFeatureName_SharedFenceMTLSharedEvent);
VTK_CHECK_VALUE(WGPUSType_DawnAdapterPropertiesPowerPreference);
VTK_CHECK_VALUE(WGPUSType_SharedTextureMemoryOpaqueFDDescriptor);
VTK_CHECK_VALUE(WGPUSType_SharedTextureMemoryDXGISharedHandleDescriptor);
VTK_CHECK_VALUE(WGPUSType_SharedTextureMemoryIOSurfaceDescriptor);
VTK_CHECK_VALUE(WGPUSType_SharedTextureMemoryVkImageLayoutBeginState);
VTK_CHECK_VALUE(WGPUSType_SharedTextureMemoryVkImageLayoutEndState);
VTK_CHECK_VALUE(WGPUSType_SharedFenceVkSemaphoreOpaqueFDExportInfo);
VTK_CHECK_VALUE(WGPUSharedFenceType_VkSemaphoreOpaqueFD);

VTK_CHECK_SIZE(WGPUDawnAdapterPropertiesPowerPreference);
VTK_CHECK_MEMBER(WGPUDawnAdapterPropertiesPowerPreference, chain);
VTK_CHECK_MEMBER(WGPUDawnAdapterPropertiesPowerPreference, powerPreference);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryDescriptor);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryDescriptor, nextInChain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryDescriptor, label);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryIOSurfaceDescriptor);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryIOSurfaceDescriptor, chain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryIOSurfaceDescriptor, ioSurface);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryIOSurfaceDescriptor, allowStorageBinding);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryDXGISharedHandleDescriptor);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryDXGISharedHandleDescriptor, chain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryDXGISharedHandleDescriptor, handle);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryDXGISharedHandleDescriptor, useKeyedMutex);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryOpaqueFDDescriptor);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, chain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, vkImageCreateInfo);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, memoryFD);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, memoryTypeIndex);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, allocationSize);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryOpaqueFDDescriptor, dedicatedAllocation);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryVkImageLayoutBeginState);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutBeginState, chain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutBeginState, oldLayout);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutBeginState, newLayout);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryVkImageLayoutEndState);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutEndState, chain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutEndState, oldLayout);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryVkImageLayoutEndState, newLayout);

VTK_CHECK_SIZE(WGPUSharedFenceExportInfo);
VTK_CHECK_MEMBER(WGPUSharedFenceExportInfo, nextInChain);
VTK_CHECK_MEMBER(WGPUSharedFenceExportInfo, type);

VTK_CHECK_SIZE(WGPUSharedFenceVkSemaphoreOpaqueFDExportInfo);
VTK_CHECK_MEMBER(WGPUSharedFenceVkSemaphoreOpaqueFDExportInfo, chain);
VTK_CHECK_MEMBER(WGPUSharedFenceVkSemaphoreOpaqueFDExportInfo, handle);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryBeginAccessDescriptor);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, nextInChain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, concurrentRead);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, initialized);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, fenceCount);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, fences);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, signaledValueCount);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryBeginAccessDescriptor, signaledValues);

VTK_CHECK_SIZE(WGPUSharedTextureMemoryEndAccessState);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, nextInChain);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, initialized);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, fenceCount);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, fences);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, signaledValueCount);
VTK_CHECK_MEMBER(WGPUSharedTextureMemoryEndAccessState, signaledValues);

// A static library needs a symbol.
int vtkWebGPUDawnExtensionsCheck()
{
  return 0;
}
