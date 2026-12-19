// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUSlangParameterBlocks_h
#define vtkWebGPUSlangParameterBlocks_h

#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkDataArray.h"
#include "vtkSmartPointer.h"
#include "vtkTimeStamp.h"
#include "vtkWeakPointer.h"
#include "vtkWebGPURenderTextureDeviceResource.h"

#include <cstdint>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkObject;
class vtkProperty;
class vtkRenderer;
class vtkShaderProperty;
class vtkWebGPUConfiguration;

class VTKRENDERINGWEBGPU_NO_EXPORT vtkWebGPUSlangParameterBlocks
{
public:
  using Parameters = vtkWebGPUSlangInternals::Parameters;

  struct Texture
  {
    std::uint32_t Binding = 0;
    bool Sampler = false;
    vtkSmartPointer<vtkWebGPURenderTextureDeviceResource> DeviceResource;
    // The device resource is modified when it replaces the GPU texture, view or sampler that a
    // bind group holds, for example after its image is resized in place.
    vtkMTimeType Loaded = 0;
    bool operator==(const Texture& other) const
    {
      return this->Binding == other.Binding && this->Sampler == other.Sampler &&
        this->DeviceResource == other.DeviceResource && this->Loaded == other.Loaded;
    }
  };

  /// A StructuredBuffer field's storage buffer: the shader property's device buffer
  /// (vtkWebGPUSlangDeviceBuffers) of its SetSlangBuffer array or computed buffer.
  struct StorageBuffer
  {
    std::uint32_t Binding = 0;
    vtkWebGPU::Buffer Buffer;
    std::uint64_t SizeBytes = 0;
  };

  Parameters Plan;
  std::vector<vtkWebGPU::Buffer> UniformBuffers;
  vtkTimeStamp LastUploaded;
  bool LastInteractive = false;
  /// The property the uniforms were last uploaded from: another one is uploaded whatever
  /// its MTime.
  vtkWeakPointer<vtkShaderProperty> LastProperty;
  std::string UniformProblems;
  std::vector<Texture> Textures;
  std::string TextureProblems;
  std::string ReportedTextureProblems;
  std::vector<StorageBuffer> StorageBuffers;
  vtkTimeStamp BindingsModified;
  std::string LayoutSignature;

  void Release();

  // The plan's textures and storage buffers: true when a binding changed (a new
  // texture, a buffer made or resized), so the bind group must be made again. A
  // modified array is uploaded into its buffer without changing the binding. Without a
  // reporter, the textures and buffers that cannot be bound are only recorded, for
  // ReportTextureProblems to warn about once the plan they were checked against is final.
  bool UpdateTextures(vtkRenderer* renderer, vtkShaderProperty* shaderProperty,
    vtkProperty* property, vtkObject* reporter);

  void ReportTextureProblems(vtkObject* reporter);

  bool HasTexture(const Parameters::Resource& resource) const;

  void CreateBuffers(vtkWebGPUConfiguration* configuration, const std::string& description);

  void AppendLayoutEntries(
    std::vector<WGPUBindGroupLayoutEntry>& entries, WGPUShaderStage visibility);

  void AppendBindGroupEntries(std::vector<WGPUBindGroupEntry>& entries) const;

  /**
   * The property's custom uniforms into the blocks, when they changed. A
   * vtkWebGPUShaderProperty's interactive uniforms take the place of fragment uniforms of
   * the same names when `desiredUpdateRate` (the render window's) reaches its
   * InteractiveUpdateRate.
   */
  void Upload(vtkWebGPUConfiguration* configuration, vtkShaderProperty* property,
    vtkObject* reporter, double desiredUpdateRate = 0.0);
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUSlangParameterBlocks.h
