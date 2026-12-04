// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "Private/vtkWebGPUAMRMapperInternals.h"
#include "ComputeAMRVolume.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUBufferInternals.h"
#include "Private/vtkWebGPUComputePassInternals.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkWebGPURenderer.h"

#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"

#include "vtkAMRToBricksHelper.h"
#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkHyperTreeGrid.h"
#include "vtkMatrix4x4.h"
#include "vtkOverlappingAMR.h"
#include "vtkPiecewiseFunction.h"
#include "vtkRenderer.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUCommandEncoderDebugGroup.h"
#include "vtkWebGPUComputeBuffer.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputePipeline.h"
#include "vtkWebGPURenderWindow.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

// C++ struct layouts must match the WGSL std430 storage-buffer strides.
static_assert(sizeof(vtkAMRToBricksHelper::vtkExaBVHNode) == 32,
  "Error: vtkHTGBVHNode size must be exactly 32 bytes for WGSL std430 layout!");

static_assert(sizeof(vtkAMRToBricksHelper::vtkExaABR) == 48,
  "Error: vtkHTGABR size must be exactly 48 bytes for WGSL std430 layout!");

static_assert(sizeof(vtkAMRToBricksHelper::vtkExaBrick) == 48,
  "Error: vtkHTGBrick size must be exactly 48 bytes for WGSL std430 layout!");

// Float counts for the two uniform buffers; match the WGSL structs.
// CameraData: 2 mat4x4. VolumeParams: 2 vec4 + vec2 + 2 f32 + vec3.
static constexpr size_t CAMERA_UNIFORM_FLOAT_COUNT = 32;
static constexpr size_t VOLUME_PARAMS_FLOAT_COUNT = 16;

vtkStandardNewMacro(vtkWebGPUAMRMapperInternals);

namespace
{
// Update a compute buffer, growing the GPU allocation first if the new
// payload exceeds what was allocated at AddBuffer time (UpdateBufferData
// alone rejects larger payloads).
template <typename T>
void UpdateOrResizeBuffer(vtkWebGPUComputePass* pass, int index, const std::vector<T>& data)
{
  const size_t newBytes = data.size() * sizeof(T);
  if (newBytes > pass->GetBufferByteSize(index))
  {
    pass->ResizeBuffer(index, static_cast<vtkIdType>(newBytes));
  }
  const uint8_t* ptr = reinterpret_cast<const uint8_t*>(data.data());
  pass->UpdateBufferData(index, std::vector<uint8_t>(ptr, ptr + newBytes));
}
}

//------------------------------------------------------------------------------
vtkWebGPUAMRMapperInternals::vtkWebGPUAMRMapperInternals() {}

//------------------------------------------------------------------------------
vtkWebGPUAMRMapperInternals::~vtkWebGPUAMRMapperInternals() {}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapperInternals::SetInput(vtkDataObject* input)
{
  if (this->Input != input)
  {
    this->Input = input;
    // One code path for both HTG and OverlappingAMR: the factory picks the
    // right vtkAMRToBricksHelper subclass.
    this->BricksHelper = vtkAMRToBricksHelper::NewForInput(input);
    // Invalidate the brick cache: the new input's MTime may predate the last
    // build, which would otherwise skip the rebuild.
    this->BuildTime = vtkTimeStamp();
    this->UploadTime = vtkTimeStamp();
    this->TransferFunctionMTime = 0;
    this->ColorTransferFunctionMTime = 0;
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapperInternals::UpdateBricks()
{
  if (!this->Input || !this->BricksHelper)
  {
    return;
  }

  this->BricksHelper->SetMaxTraversalDepth(this->MaxTraversalDepth);

  if (this->Input->GetMTime() <= this->BuildTime)
  {
    return;
  }

  this->CachedBricks = this->BricksHelper->BuildBricks();

  this->BuildTime.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapperInternals::UploadToGPU()
{
  if (!this->Input || this->CachedBricks.Scalars.empty())
  {
    return;
  }

  if (this->BuildTime <= this->UploadTime)
  {
    return;
  }

  auto bounds = this->CachedBricks.GlobalBounds;

  // Guard against degenerate (flat) axes: normalize by 1.0 instead of ~0.
  constexpr double MIN_DOMAIN_EXTENT = 1e-6;
  double globalMin[3] = { bounds[0], bounds[2], bounds[4] };
  double globalExtent[3] = { (bounds[1] - bounds[0]) > MIN_DOMAIN_EXTENT ? (bounds[1] - bounds[0])
                                                                         : 1.0,
    (bounds[3] - bounds[2]) > MIN_DOMAIN_EXTENT ? (bounds[3] - bounds[2]) : 1.0,
    (bounds[5] - bounds[4]) > MIN_DOMAIN_EXTENT ? (bounds[5] - bounds[4]) : 1.0 };

  // Scalars (binding 0)
  if (this->ScalarsBufferIndex < 0)
  {
    this->ScalarsBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
    this->ScalarsBuffer->SetGroup(0);
    this->ScalarsBuffer->SetBinding(0);
    this->ScalarsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    this->ScalarsBuffer->SetData(this->CachedBricks.Scalars);
    this->ScalarsBuffer->SetLabel("HTGScalars");

    this->ScalarsBufferIndex = this->ComputePass->AddBuffer(this->ScalarsBuffer);
  }
  else
  {
    UpdateOrResizeBuffer(this->ComputePass, this->ScalarsBufferIndex, this->CachedBricks.Scalars);
  }

  // Bricks (binding 1), bounds normalized to the unit box
  auto normalizedBricks = this->CachedBricks.Bricks;
  for (auto& brick : normalizedBricks)
  {
    brick.Bounds[0] = static_cast<float>((brick.Bounds[0] - globalMin[0]) / globalExtent[0]);
    brick.Bounds[1] = static_cast<float>((brick.Bounds[1] - globalMin[0]) / globalExtent[0]);
    brick.Bounds[2] = static_cast<float>((brick.Bounds[2] - globalMin[1]) / globalExtent[1]);
    brick.Bounds[3] = static_cast<float>((brick.Bounds[3] - globalMin[1]) / globalExtent[1]);
    brick.Bounds[4] = static_cast<float>((brick.Bounds[4] - globalMin[2]) / globalExtent[2]);
    brick.Bounds[5] = static_cast<float>((brick.Bounds[5] - globalMin[2]) / globalExtent[2]);
  }

  // SetData is templated and stores the pointer without copying, so the brick
  // vector can be passed directly on creation. UpdateBufferData requires an
  // arithmetic element type, so updates go through a byte view.
  if (this->BricksBufferIndex < 0)
  {
    this->BricksBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
    this->BricksBuffer->SetGroup(0);
    this->BricksBuffer->SetBinding(1);
    this->BricksBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    this->BricksBuffer->SetData(normalizedBricks);
    this->BricksBuffer->SetLabel("HTGBricks");

    this->BricksBufferIndex = this->ComputePass->AddBuffer(this->BricksBuffer);
  }
  else
  {
    UpdateOrResizeBuffer(this->ComputePass, this->BricksBufferIndex, normalizedBricks);
  }

  // ABRs (binding 2), bounds normalized to the unit box; FinestCellWidth is
  // normalized by the domain diagonal so the shader can scale it back to
  // world units with box_diag.
  const double boxDiag = std::sqrt(globalExtent[0] * globalExtent[0] +
    globalExtent[1] * globalExtent[1] + globalExtent[2] * globalExtent[2]);
  auto normalizedABRs = this->CachedBricks.ABRs;
  for (auto& abr : normalizedABRs)
  {
    abr.Bounds[0] = static_cast<float>((abr.Bounds[0] - globalMin[0]) / globalExtent[0]);
    abr.Bounds[1] = static_cast<float>((abr.Bounds[1] - globalMin[0]) / globalExtent[0]);
    abr.Bounds[2] = static_cast<float>((abr.Bounds[2] - globalMin[1]) / globalExtent[1]);
    abr.Bounds[3] = static_cast<float>((abr.Bounds[3] - globalMin[1]) / globalExtent[1]);
    abr.Bounds[4] = static_cast<float>((abr.Bounds[4] - globalMin[2]) / globalExtent[2]);
    abr.Bounds[5] = static_cast<float>((abr.Bounds[5] - globalMin[2]) / globalExtent[2]);
    abr.FinestCellWidth = static_cast<float>(abr.FinestCellWidth / boxDiag);
  }

  if (this->ABRBufferIndex < 0)
  {
    this->ABRBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
    this->ABRBuffer->SetGroup(0);
    this->ABRBuffer->SetBinding(2);
    this->ABRBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    this->ABRBuffer->SetData(normalizedABRs);
    this->ABRBuffer->SetLabel("HTGABRs");

    this->ABRBufferIndex = this->ComputePass->AddBuffer(this->ABRBuffer);
  }
  else
  {
    UpdateOrResizeBuffer(this->ComputePass, this->ABRBufferIndex, normalizedABRs);
  }

  // ABR brick lists (binding 7)
  if (this->ABRBrickListsBufferIndex < 0)
  {
    this->ABRBrickListsBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
    this->ABRBrickListsBuffer->SetGroup(0);
    this->ABRBrickListsBuffer->SetBinding(7);
    this->ABRBrickListsBuffer->SetMode(
      vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    this->ABRBrickListsBuffer->SetData(this->CachedBricks.ABRBrickLists);
    this->ABRBrickListsBuffer->SetLabel("HTGABRBrickLists");

    this->ABRBrickListsBufferIndex = this->ComputePass->AddBuffer(this->ABRBrickListsBuffer);
  }
  else
  {
    UpdateOrResizeBuffer(
      this->ComputePass, this->ABRBrickListsBufferIndex, this->CachedBricks.ABRBrickLists);
  }

  if (this->CachedBricks.InterfaceData.empty() && this->InterfaceBufferIndex < 0)
  {
    std::vector<float> dummyInterface = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f };
    this->InterfaceBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
    this->InterfaceBuffer->SetGroup(0);
    this->InterfaceBuffer->SetBinding(8);
    this->InterfaceBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    this->InterfaceBuffer->SetData(dummyInterface);
    this->InterfaceBuffer->SetLabel("HTGInterfaceData");
    this->InterfaceBufferIndex = this->ComputePass->AddBuffer(this->InterfaceBuffer);
  }
  if (!this->CachedBricks.InterfaceData.empty())
  {
    auto normalizedInterface = this->CachedBricks.InterfaceData;
    size_t numInterfaceCells = normalizedInterface.size() / 6;
    for (size_t i = 0; i < numInterfaceCells; ++i)
    {
      size_t base = i * 6;
      float nx = normalizedInterface[base + 0];
      float ny = normalizedInterface[base + 1];
      float nz = normalizedInterface[base + 2];
      float d1 = normalizedInterface[base + 3];
      float d2 = normalizedInterface[base + 4];

      // n_norm = n * globalExtent, d_norm = d + dot(n, globalMin)
      normalizedInterface[base + 0] = nx * static_cast<float>(globalExtent[0]);
      normalizedInterface[base + 1] = ny * static_cast<float>(globalExtent[1]);
      normalizedInterface[base + 2] = nz * static_cast<float>(globalExtent[2]);

      float dotNMin = nx * static_cast<float>(globalMin[0]) +
        ny * static_cast<float>(globalMin[1]) + nz * static_cast<float>(globalMin[2]);
      normalizedInterface[base + 3] = d1 + dotNMin;
      normalizedInterface[base + 4] = d2 + dotNMin;
    }

    if (this->InterfaceBufferIndex < 0)
    {
      this->InterfaceBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
      this->InterfaceBuffer->SetGroup(0);
      this->InterfaceBuffer->SetBinding(8);
      this->InterfaceBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
      this->InterfaceBuffer->SetData(normalizedInterface);
      this->InterfaceBuffer->SetLabel("HTGInterfaceData");

      this->InterfaceBufferIndex = this->ComputePass->AddBuffer(this->InterfaceBuffer);
    }
    else
    {
      UpdateOrResizeBuffer(this->ComputePass, this->InterfaceBufferIndex, normalizedInterface);
    }
  }

  if (!this->CachedBricks.BVHNodes.empty())
  {
    // Normalize BVH bounds like the brick bounds
    auto normalizedBVH = this->CachedBricks.BVHNodes;
    for (auto& node : normalizedBVH)
    {
      node.BoundsMin[0] = static_cast<float>((node.BoundsMin[0] - globalMin[0]) / globalExtent[0]);
      node.BoundsMax[0] = static_cast<float>((node.BoundsMax[0] - globalMin[0]) / globalExtent[0]);
      node.BoundsMin[1] = static_cast<float>((node.BoundsMin[1] - globalMin[1]) / globalExtent[1]);
      node.BoundsMax[1] = static_cast<float>((node.BoundsMax[1] - globalMin[1]) / globalExtent[1]);
      node.BoundsMin[2] = static_cast<float>((node.BoundsMin[2] - globalMin[2]) / globalExtent[2]);
      node.BoundsMax[2] = static_cast<float>((node.BoundsMax[2] - globalMin[2]) / globalExtent[2]);
    }

    if (this->BVHBufferIndex < 0)
    {
      this->BVHBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
      this->BVHBuffer->SetGroup(0);
      this->BVHBuffer->SetBinding(6);
      this->BVHBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
      this->BVHBuffer->SetData(normalizedBVH);
      this->BVHBuffer->SetLabel("HTGBVHNodes");

      this->BVHBufferIndex = this->ComputePass->AddBuffer(this->BVHBuffer);
    }
    else
    {
      UpdateOrResizeBuffer(this->ComputePass, this->BVHBufferIndex, normalizedBVH);
    }
  }

  this->UploadTime.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapperInternals::Render(vtkRenderer* renderer, vtkVolume* vol)
{
  if (!this->Input || !renderer || !vol)
  {
    return;
  }

  auto wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (!wgpuRenderWindow)
  {
    return;
  }

  this->UpdateBricks();
  if (this->CachedBricks.Scalars.empty())
  {
    return;
  }

  int* windowSize = wgpuRenderWindow->GetSize();
  int width = windowSize[0];
  int height = windowSize[1];
  if (width <= 0 || height <= 0)
  {
    return;
  }

  // Lazily create the compute pipeline/pass on first render
  if (!this->ComputePipeline)
  {
    auto wgpuConfig = wgpuRenderWindow->GetWGPUConfiguration();
    if (wgpuConfig)
    {
      WGPUDevice device = wgpuConfig->GetDevice();
      if (device)
      {
        // Capture pipeline-creation validation errors
        wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
      }
    }

    this->ComputePipeline = vtkSmartPointer<vtkWebGPUComputePipeline>::New();
    this->ComputePipeline->SetLabel("WebGPU HTG Volume pipeline");
    this->ComputePipeline->SetWGPUConfiguration(wgpuConfig);

    this->ComputePass = this->ComputePipeline->CreateComputePass();
    this->ComputePass->SetShaderSource(ComputeAMRVolume);
    this->ComputePass->SetShaderEntryPoint("main");
    this->ComputePass->SetLabel("HTG main compute pass");

    auto wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
    if (wgpuRenderer)
    {
      wgpuRenderer->AddPostRenderComputePipeline(this->ComputePipeline);
    }
  }

  // Framebuffer as the compute pass's storage texture (binding 3)
  if (!this->FramebufferRenderTexture)
  {
    this->FramebufferRenderTexture = wgpuRenderWindow->AcquireFramebufferRenderTexture();

    int textureIndex = this->ComputePass->AddRenderTexture(this->FramebufferRenderTexture);

    vtkSmartPointer<vtkWebGPUComputeTextureView> renderTargetView =
      this->ComputePass->CreateTextureView(textureIndex);

    renderTargetView->SetGroup(0);
    renderTargetView->SetBinding(3);
    renderTargetView->SetFormat(vtkWebGPUComputeTexture::TextureFormat::RGBA8_UNORM);
    renderTargetView->SetMode(vtkWebGPUComputeTextureView::TextureViewMode::WRITE_ONLY_STORAGE);
    renderTargetView->SetLabel("HTGFramebufferView");

    this->ComputePass->AddTextureView(renderTargetView);
  }

  vtkVolumeProperty* volProperty = vol->GetProperty();
  vtkColorTransferFunction* colorTF =
    volProperty ? volProperty->GetRGBTransferFunction(0) : nullptr;

  // Scalar range for the transfer function: prefer the bricks' range (valid
  // cells only, blanked-cell sentinels excluded); fall back to the input's
  // scalars or the CTF.
  double scalarRange[2] = { 0.0, 1.0 };

  if (!this->CachedBricks.Scalars.empty() &&
    this->CachedBricks.ScalarMax > this->CachedBricks.ScalarMin)
  {
    scalarRange[0] = this->CachedBricks.ScalarMin;
    scalarRange[1] = this->CachedBricks.ScalarMax;
  }
  else if (auto* htg = vtkHyperTreeGrid::SafeDownCast(this->Input))
  {
    if (htg->GetCellData() && htg->GetCellData()->GetScalars())
    {
      htg->GetCellData()->GetScalars()->GetRange(scalarRange);
    }
    else if (colorTF)
    {
      colorTF->GetRange(scalarRange);
    }
  }
  else if (colorTF)
  {
    colorTF->GetRange(scalarRange);
  }

  // Color/opacity transfer function as a lookup texture (binding 5)
  vtkPiecewiseFunction* opacityTF = volProperty ? volProperty->GetScalarOpacity(0) : nullptr;
  // Only rebuild/re-upload the LUT when a transfer function actually changed
  // (or on first use).
  const bool tfChanged = (colorTF && colorTF->GetMTime() > this->ColorTransferFunctionMTime) ||
    (opacityTF && opacityTF->GetMTime() > this->TransferFunctionMTime);
  if (colorTF && (tfChanged || !this->ColorTableTexture))
  {
    const int colorTableSize = this->ColorTableSize;

    std::vector<double> rgbTable(colorTableSize * 3);
    colorTF->GetTable(scalarRange[0], scalarRange[1], colorTableSize, rgbTable.data());

    std::vector<unsigned char> rgbaTable(colorTableSize * 4);

    for (int i = 0; i < colorTableSize; ++i)
    {
      double scalarVal = scalarRange[0] + (scalarRange[1] - scalarRange[0]) * (i / 255.0);

      double alpha = opacityTF ? opacityTF->GetValue(scalarVal) : 1.0;

      rgbaTable[i * 4 + 0] = static_cast<unsigned char>(rgbTable[i * 3 + 0] * 255.0);
      rgbaTable[i * 4 + 1] = static_cast<unsigned char>(rgbTable[i * 3 + 1] * 255.0);
      rgbaTable[i * 4 + 2] = static_cast<unsigned char>(rgbTable[i * 3 + 2] * 255.0);
      rgbaTable[i * 4 + 3] = static_cast<unsigned char>(alpha * 255.0);
    }

    if (!this->ColorTableTexture)
    {
      this->ColorTableTexture = vtkSmartPointer<vtkWebGPUComputeTexture>::New();
      this->ColorTableTexture->SetSize(colorTableSize, 1, 1);
      this->ColorTableTexture->SetFormat(vtkWebGPUComputeTexture::TextureFormat::RGBA8_UNORM);
      this->ColorTableTexture->SetMode(vtkWebGPUComputeTexture::TextureMode::READ_ONLY);
      this->ColorTableTexture->SetLabel("ColorTransferFunctionTexture");

      this->ColorTableTexture->SetData(rgbaTable);
      this->ColorTableTextureIndex = this->ComputePass->AddTexture(this->ColorTableTexture);

      this->ColorTableTextureView =
        this->ComputePass->CreateTextureView(this->ColorTableTextureIndex);
      this->ColorTableTextureView->SetGroup(0);
      this->ColorTableTextureView->SetBinding(5);
      this->ColorTableTextureView->SetMode(vtkWebGPUComputeTextureView::TextureViewMode::READ_ONLY);
      this->ColorTableTextureView->SetLabel("ColorTransferFunctionView");

      this->ComputePass->AddTextureView(this->ColorTableTextureView);
    }
    else
    {
      // Push the updated LUT to the GPU (SetData alone only changes the CPU
      // pointer; the texture must be re-uploaded explicitly).
      this->ComputePass->UpdateTextureData(this->ColorTableTextureIndex, rgbaTable);
    }
    this->ColorTransferFunctionMTime = colorTF->GetMTime();
  }

  // Per-ABR max opacity over the ABR's scalar range (paper §4.1): regions
  // whose max opacity is 0 are fully transparent and skipped during traversal (space skipping).
  const bool transferFunctionChanged =
    opacityTF && opacityTF->GetMTime() > this->TransferFunctionMTime;
  if (opacityTF && transferFunctionChanged)
  {
    const double* tfData = opacityTF->GetDataPointer();
    for (auto& abr : this->CachedBricks.ABRs)
    {
      double maxOpacity =
        std::max(opacityTF->GetValue(abr.ScalarMin), opacityTF->GetValue(abr.ScalarMax));
      for (int i = 0; i < opacityTF->GetSize(); ++i)
      {
        double x = tfData[2 * i];
        if (x > abr.ScalarMin && x < abr.ScalarMax)
        {
          maxOpacity = std::max(maxOpacity, opacityTF->GetValue(x));
        }
      }
      abr.MaxOpacity = static_cast<float>(maxOpacity);
    }
  }

  // Re-upload the ABR buffer when only the transfer function changed (the
  // input/bricks did not, so UploadToGPU would not run again).
  if (transferFunctionChanged && this->ABRBufferIndex >= 0 && !this->CachedBricks.ABRs.empty())
  {
    auto normalizedABRs = this->CachedBricks.ABRs;
    const double boxDiag = std::sqrt(this->GlobalExtent[0] * this->GlobalExtent[0] +
      this->GlobalExtent[1] * this->GlobalExtent[1] +
      this->GlobalExtent[2] * this->GlobalExtent[2]);
    for (auto& abr : normalizedABRs)
    {
      abr.Bounds[0] =
        static_cast<float>((abr.Bounds[0] - this->GlobalMin[0]) / this->GlobalExtent[0]);
      abr.Bounds[1] =
        static_cast<float>((abr.Bounds[1] - this->GlobalMin[0]) / this->GlobalExtent[0]);
      abr.Bounds[2] =
        static_cast<float>((abr.Bounds[2] - this->GlobalMin[1]) / this->GlobalExtent[1]);
      abr.Bounds[3] =
        static_cast<float>((abr.Bounds[3] - this->GlobalMin[1]) / this->GlobalExtent[1]);
      abr.Bounds[4] =
        static_cast<float>((abr.Bounds[4] - this->GlobalMin[2]) / this->GlobalExtent[2]);
      abr.Bounds[5] =
        static_cast<float>((abr.Bounds[5] - this->GlobalMin[2]) / this->GlobalExtent[2]);
      abr.FinestCellWidth = static_cast<float>(abr.FinestCellWidth / boxDiag);
    }
    UpdateOrResizeBuffer(this->ComputePass, this->ABRBufferIndex, normalizedABRs);
  }
  if (opacityTF)
  {
    this->TransferFunctionMTime = opacityTF->GetMTime();
  }

  // Camera uniform (binding 4)
  vtkCamera* camera = renderer->GetActiveCamera();
  if (camera)
  {
    vtkMatrix4x4* viewMat = camera->GetModelViewTransformMatrix();
    vtkNew<vtkMatrix4x4> invViewMat;
    vtkMatrix4x4::Invert(viewMat, invViewMat);

    // WebGPU clip depth is [0, 1] (GL is [-1, 1]): remap z via correction
    double clippingRange[2];
    camera->GetClippingRange(clippingRange);
    vtkMatrix4x4* projMat = camera->GetProjectionTransformMatrix(
      renderer->GetTiledAspectRatio(), clippingRange[0], clippingRange[1]);

    vtkNew<vtkMatrix4x4> correction;
    correction->Identity();
    correction->SetElement(2, 2, 0.5);
    correction->SetElement(2, 3, 0.5);

    vtkNew<vtkMatrix4x4> correctedProjMat;
    vtkMatrix4x4::Multiply4x4(correction, projMat, correctedProjMat);

    vtkNew<vtkMatrix4x4> invProjMat;
    vtkMatrix4x4::Invert(correctedProjMat, invProjMat);

    std::vector<float> cameraData(CAMERA_UNIFORM_FLOAT_COUNT, 0.0f);

    // invView (0..15) Column-Major
    // invProj (16..31) Column-Major
    for (int col = 0; col < 4; ++col)
    {
      for (int row = 0; row < 4; ++row)
      {
        cameraData[col * 4 + row] = static_cast<float>(invViewMat->GetElement(row, col));
        cameraData[16 + col * 4 + row] = static_cast<float>(invProjMat->GetElement(row, col));
      }
    }

    if (this->CameraBufferIndex < 0)
    {
      this->CameraBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
      this->CameraBuffer->SetGroup(0);
      this->CameraBuffer->SetBinding(4);
      this->CameraBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::UNIFORM_BUFFER);
      this->CameraBuffer->SetLabel("CameraUniformBuffer");

      this->CameraBuffer->SetData(cameraData);
      this->CameraBufferIndex = this->ComputePass->AddBuffer(this->CameraBuffer);
    }
    else
    {
      UpdateOrResizeBuffer(this->ComputePass, this->CameraBufferIndex, cameraData);
    }
  }

  // Volume params uniform (binding 9): dataset bounds, TF range, flags, bg
  {
    std::vector<float> paramsData(VOLUME_PARAMS_FLOAT_COUNT, 0.0f);

    // [0..5] world-space dataset bounds from the bricks, [6..7] padding
    paramsData[0] = this->CachedBricks.GlobalBounds[0];
    paramsData[1] = this->CachedBricks.GlobalBounds[1];
    paramsData[2] = this->CachedBricks.GlobalBounds[2];
    paramsData[3] = this->CachedBricks.GlobalBounds[3];
    paramsData[4] = this->CachedBricks.GlobalBounds[4];
    paramsData[5] = this->CachedBricks.GlobalBounds[5];

    // [8..9] scalarRange, [10] interfaceRenderEnabled flag, [11] sampling rate
    paramsData[8] = static_cast<float>(scalarRange[0]);
    paramsData[9] = static_cast<float>(scalarRange[1]);
    paramsData[10] = this->InterfaceRenderEnabled ? 1.0f : 0.0f;
    paramsData[11] = static_cast<float>(this->SamplingRate);

    // [12..14] renderer background color, composited behind the volume
    double bg[3];
    renderer->GetBackground(bg);
    paramsData[12] = static_cast<float>(bg[0]);
    paramsData[13] = static_cast<float>(bg[1]);
    paramsData[14] = static_cast<float>(bg[2]);

    if (this->ParamsBufferIndex < 0)
    {
      this->ParamsBuffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
      this->ParamsBuffer->SetGroup(0);
      this->ParamsBuffer->SetBinding(9);
      this->ParamsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::UNIFORM_BUFFER);
      this->ParamsBuffer->SetLabel("VolumeParamsUniformBuffer");

      this->ParamsBuffer->SetData(paramsData);
      this->ParamsBufferIndex = this->ComputePass->AddBuffer(this->ParamsBuffer);
    }
    else
    {
      UpdateOrResizeBuffer(this->ComputePass, this->ParamsBufferIndex, paramsData);
    }
  }

  this->UploadToGPU();

  // Dispatch one 16x16 workgroup per 16x16 pixel tile
  int groupsX = std::ceil(width / 16.0f);
  int groupsY = std::ceil(height / 16.0f);

  this->ComputePass->SetWorkgroups(groupsX, groupsY, 1);
  this->ComputePass->Dispatch();
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapperInternals::PrintSelf(ostream& os, vtkIndent indent)
{
  os << indent << "Compute HTG Mapper Internals: " << this << std::endl;
}

VTK_ABI_NAMESPACE_END
