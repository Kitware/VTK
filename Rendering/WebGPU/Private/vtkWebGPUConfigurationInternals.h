// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkWebGPUConfigurationInternals_h
#define vtkWebGPUConfigurationInternals_h

#include "Private/vtkWebGPUHandle.h" // for the handle types
#include "vtkWebGPUConfiguration.h"
#include "vtk_wgpu.h"

#include <atomic>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPUConfigurationInternals
{
public:
  ~vtkWebGPUConfigurationInternals();

  vtkWebGPU::Adapter Adapter;
  vtkWebGPU::Device Device;
  std::atomic<bool> RequestComplete{ false };
  bool DeviceReady = false;
  bool Timedout = false;

  // in milliseconds
  static double DefaultTimeout;
  // We only keep one webgpu Instance around.
  static vtkWebGPU::Instance Instance;
  // Helps clean up the instance after it is no longer needed.
  static std::size_t InstanceCount;

  WGPULimits RequiredLimits = WGPU_LIMITS_INIT;
  std::vector<WGPUFeatureName> RequiredFeatures;
  // Optional features asked for through vtkWebGPUConfiguration::RequestFeature().
  std::vector<WGPUFeatureName> RequestedFeatures;

  // Buffers whose last reference must not be dropped inside a WebGPU callback.
  // See vtkWebGPUConfiguration::DeferBufferRelease.
  // Buffers whose last reference must not be dropped inside a WebGPU callback;
  // see vtkWebGPUConfiguration::DeferBufferRelease.
  std::vector<vtkWebGPU::Buffer> BuffersPendingRelease;

  static void AddInstanceRef();

  static void ReleaseInstanceRef();

  static WGPUBackendType ToWGPUBackendType(vtkWebGPUConfiguration::BackendType backend);

  static vtkWebGPUConfiguration::BackendType FromWGPUBackendType(WGPUBackendType backend);

  static WGPUPowerPreference ToWGPUPowerPreferenceType(
    vtkWebGPUConfiguration::PowerPreferenceType powerPreference);

  /**
   * Stores the adapter limits for device creation. Returns false if the query fails.
   */
  bool PopulateRequiredLimits(WGPUAdapter adapter);

  /**
   * Stores the required features for querying the device in the RequiredFeatures vector of this
   * ConfigurationInternals.
   *
   * Optional features, including the ones in RequestedFeatures, are requested only when `adapter`
   * reports support for them.
   */
  void PopulateRequiredFeatures(WGPUAdapter adapter);
};
VTK_ABI_NAMESPACE_END

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUConfigurationInternals.h
