// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkWebGPUAMRMapperInternals_h
#define vtkWebGPUAMRMapperInternals_h

#include "vtkAMRToBricksHelper.h" // ExaBricks cache + NewForInput factory
#include "vtkObject.h"
#include "vtkRenderingWebGPUModule.h"
#include "vtkSmartPointer.h"
#include "vtkTimeStamp.h"
#include "vtkWebGPUComputeRenderTexture.h"
#include "vtkWebGPUComputeTexture.h"
#include "vtkWebGPUComputeTextureView.h"
#include "vtk_wgpu.h"

class vtkDataObject;
class vtkRenderer;
class vtkVolume;
class vtkWebGPUComputeBuffer;
class vtkWebGPUComputePass;
class vtkWebGPUComputePipeline;
class vtkWebGPURenderWindow;

VTK_ABI_NAMESPACE_BEGIN

/**
 * @class vtkWebGPUAMRMapperInternals
 * @brief GPU state for vtkWebGPUAMRMapper: converts the input
 *        (HTG or OverlappingAMR) to ExaBricks via vtkAMRToBricksHelper,
 *        uploads the structures once per input change, and dispatches the
 *        WGSL ray-marching compute pass (ComputeAMRVolume.wgsl).
 *
 * Bindings (group 0): 0 scalars, 1 bricks, 2 ABRs, 3 framebuffer storage
 * texture, 4 camera uniform, 5 color table, 6 BVH, 7 ABR brick lists,
 * 8 interface data.
 */
class VTKRENDERINGWEBGPU_NO_EXPORT vtkWebGPUAMRMapperInternals : public vtkObject
{
public:
  static vtkWebGPUAMRMapperInternals* New();
  vtkTypeMacro(vtkWebGPUAMRMapperInternals, vtkObject);

  void PrintSelf(ostream& os, vtkIndent indent) override;

  /** Single input path for HTG and OverlappingAMR: picks the helper via the factory. */
  void SetInput(vtkDataObject* input);

  /** Clip mixed cells against their interface planes (off = treat all as pure). */
  void SetInterfaceRenderEnabled(bool enabled) { this->InterfaceRenderEnabled = enabled; }

  /** Scale factor on the base sampling rate (1.0 = two samples per finest cell). */
  void SetSamplingRate(double scale) { this->SamplingRate = scale; }

  /** Max AMR level traversed during brick building (0 = unlimited). */
  void SetMaxTraversalDepth(unsigned int depth) { this->MaxTraversalDepth = depth; }

  // Per-frame: rebuild bricks if the input changed, upload, dispatch.
  void Render(vtkRenderer* renderer, vtkVolume* vol);

protected:
  vtkWebGPUAMRMapperInternals();
  ~vtkWebGPUAMRMapperInternals() override;

  // Rebuild CachedBricks when Input's MTime is newer than BuildTime.
  void UpdateBricks();
  // Upload CachedBricks to the compute buffers when BuildTime > UploadTime.
  void UploadToGPU();

private:
  vtkWebGPUAMRMapperInternals(const vtkWebGPUAMRMapperInternals&) = delete;
  void operator=(const vtkWebGPUAMRMapperInternals&) = delete;

  friend class vtkWebGPUAMRMapper;

  vtkDataObject* Input = nullptr;

  bool InterfaceRenderEnabled = true;
  double SamplingRate = 1.0;
  unsigned int MaxTraversalDepth = 0;

  // Caching: ExaBricks result + helper + timestamps guarding rebuild/upload
  vtkAMRToBricksHelper::vtkExaBricks CachedBricks;
  vtkSmartPointer<vtkAMRToBricksHelper> BricksHelper;
  vtkTimeStamp BuildTime;
  vtkTimeStamp UploadTime;

  // Compute pipeline + pass ("HTG main compute pass")
  vtkSmartPointer<vtkWebGPUComputePipeline> ComputePipeline;
  vtkSmartPointer<vtkWebGPUComputePass> ComputePass;

  // Storage buffers, created on first upload, updated on rebuild.
  // Index = position in the pass's buffer list (-1 = not yet added).
  vtkSmartPointer<vtkWebGPUComputeBuffer> ScalarsBuffer; // binding 0
  int ScalarsBufferIndex = -1;
  vtkSmartPointer<vtkWebGPUComputeBuffer> BricksBuffer; // binding 1
  int BricksBufferIndex = -1;
  vtkSmartPointer<vtkWebGPUComputeBuffer> ABRBuffer; // binding 2
  int ABRBufferIndex = -1;
  vtkSmartPointer<vtkWebGPUComputeBuffer> ABRBrickListsBuffer; // binding 7
  int ABRBrickListsBufferIndex = -1;
  vtkSmartPointer<vtkWebGPUComputeBuffer> InterfaceBuffer; // binding 8
  int InterfaceBufferIndex = -1;
  vtkSmartPointer<vtkWebGPUComputeBuffer> BVHBuffer; // binding 6
  int BVHBufferIndex = -1;

  // Camera uniform (binding 4)
  vtkSmartPointer<vtkWebGPUComputeBuffer> CameraBuffer;
  int CameraBufferIndex = -1;

  vtkSmartPointer<vtkWebGPUComputeBuffer> ParamsBuffer;
  int ParamsBufferIndex = -1;

  // Transfer function as a 256-entry RGBA8 lookup texture (binding 5)
  vtkSmartPointer<vtkWebGPUComputeTexture> ColorTableTexture;
  vtkSmartPointer<vtkWebGPUComputeTextureView> ColorTableTextureView;
  int ColorTableTextureIndex = -1;
  const int ColorTableSize = 256;

  // Track TF MTimes so the LUT texture and ABR max-opacity values are only
  // rebuilt/re-uploaded when the transfer functions actually changed.
  unsigned long ColorTransferFunctionMTime = 0;
  unsigned long TransferFunctionMTime = 0;

  // Domain normalization cached at upload time (needed to re-upload ABRs
  // when only the transfer function changed).
  double GlobalMin[3] = { 0.0, 0.0, 0.0 };
  double GlobalExtent[3] = { 1.0, 1.0, 1.0 };

  // Compute output written straight into the framebuffer (binding 3)
  vtkSmartPointer<vtkWebGPUComputeRenderTexture> FramebufferRenderTexture;

  int LastWindowSize[2] = { 0, 0 };
};
VTK_ABI_NAMESPACE_END

#endif
