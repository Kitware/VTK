// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUSSAOPass.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUImageProcessingStage.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkCamera.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkSSAOPassWGSL.h"
#include "vtkSSAOSlang.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <cstdint>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// The SSAOParameters of the shaders: four-component members only, so that the layout is the
// same in C++, Slang and WGSL.
struct SSAOParameters
{
  float Projection[16];
  float InverseProjection[16];
  float Viewport[4];
  float Settings[4];
  std::uint32_t Options[4];
};
static_assert(sizeof(SSAOParameters) == 176, "SSAOParameters must match the shaders");

constexpr WGPUTextureFormat OcclusionFormat = WGPUTextureFormat_R8Unorm;

const vtkWebGPUSlangInternals::Program& GetOcclusionProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkSSAOSlang,
    { "vertexMain", "occlusionMain" } };
  return program;
}

const vtkWebGPUSlangInternals::Program& GetCombineProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkSSAOSlang,
    { "vertexMain", "combineMain" } };
  return program;
}
}

class vtkWebGPUSSAOPass::vtkInternals : public vtkWebGPUImageProcessingStage
{
public:
  vtkInternals(vtkWebGPUSSAOPass* self)
    : Self(self)
  {
  }

  void Resolve(vtkWebGPURenderer* renderer, WGPUTextureView destination,
    WGPUTextureFormat destinationFormat) override;
  void ReleaseGraphicsResources() override;

  /**
   * (Re)create the occlusion texture at the size of the color texture.
   */
  WGPUTextureView GetOcclusionView(vtkWebGPUConfiguration* configuration);

  /**
   * Upload the kernel of the pass when its size changed.
   */
  void UpdateKernel(vtkWebGPUConfiguration* configuration);

  vtkWebGPUSSAOPass* Self;

  vtkWebGPU::BindGroupLayout OcclusionLayout;
  vtkWebGPU::BindGroupLayout CombineLayout;
  vtkWebGPU::RenderPipeline OcclusionPipeline;
  vtkWebGPU::RenderPipeline CombinePipeline;
  // The shader sources and the format the pipelines were created for.
  const char* OcclusionSource = nullptr;
  const char* CombineSource = nullptr;
  WGPUTextureFormat CombineFormat = WGPUTextureFormat_Undefined;
  bool CombineBlends = false;
  // The last error of the Slang compilation of each program, reported once.
  std::string OcclusionSlangError;
  std::string CombineSlangError;

  vtkWebGPU::Buffer KernelBuffer;
  unsigned int KernelBufferSize = 0;

  vtkWebGPU::Texture OcclusionTexture;
  vtkWebGPU::TextureView OcclusionView;
  std::uint32_t OcclusionWidth = 0;
  std::uint32_t OcclusionHeight = 0;
};

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPUSSAOPass::vtkInternals::GetOcclusionView(
  vtkWebGPUConfiguration* configuration)
{
  if (this->OcclusionView && this->OcclusionWidth == this->Width &&
    this->OcclusionHeight == this->Height)
  {
    return this->OcclusionView;
  }
  this->OcclusionTexture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(
    { this->Width, this->Height, 1 }, WGPUTextureDimension_2D, OcclusionFormat,
    static_cast<WGPUTextureUsage>(
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding),
    1, "SSAOOcclusionTexture"));
  this->OcclusionView = vtkWebGPU::TextureView::Acquire(
    configuration->CreateView(this->OcclusionTexture, WGPUTextureViewDimension_2D,
      WGPUTextureAspect_All, OcclusionFormat, 0, 1, "SSAOOcclusionTextureView"));
  this->OcclusionWidth = this->Width;
  this->OcclusionHeight = this->Height;
  return this->OcclusionView;
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::vtkInternals::UpdateKernel(vtkWebGPUConfiguration* configuration)
{
  vtkWebGPUSSAOPass* self = this->Self;
  if (this->KernelBuffer && this->KernelBufferSize == self->KernelSize)
  {
    return;
  }
  self->ComputeKernel();
  std::vector<float> samples(4 * self->KernelSize, 0.0f);
  for (unsigned int i = 0; i < self->KernelSize; ++i)
  {
    for (int c = 0; c < 3; ++c)
    {
      samples[4 * i + c] = self->Kernel[3 * i + c];
    }
  }
  const std::size_t size = samples.size() * sizeof(float);
  this->KernelBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(size,
    static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
    "SSAOKernel"));
  configuration->WriteBuffer(this->KernelBuffer, 0, samples.data(), size);
  this->KernelBufferSize = self->KernelSize;
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::vtkInternals::Resolve(
  vtkWebGPURenderer* renderer, WGPUTextureView destination, WGPUTextureFormat destinationFormat)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  WGPUTextureView source = this->GetColorTextureView(renderer);
  WGPUTexture depthTexture =
    wgpuRenderWindow ? wgpuRenderWindow->GetDepthStencilTexture() : nullptr;
  vtkCamera* camera = renderer->GetActiveCamera();
  if (!source || !depthTexture || !camera)
  {
    return;
  }
  int width, height, originX, originY;
  renderer->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  if (width <= 0 || height <= 0)
  {
    return;
  }
  originY = wgpuRenderWindow->GetActualSize()[1] - originY - height;

  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  WGPUDevice device = wgpuConfiguration->GetDevice();
  vtkWebGPUSSAOPass* self = this->Self;

  if (!this->OcclusionLayout)
  {
    this->OcclusionLayout = vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { { 0, WGPUShaderStage_Fragment, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2D },
          { 1, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform },
          { 2, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage } },
        "SSAOOcclusionBindGroupLayout"));
    this->CombineLayout = vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { { 0, WGPUShaderStage_Fragment, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2D },
          { 1, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform },
          { 3, WGPUShaderStage_Fragment, WGPUTextureSampleType_UnfilterableFloat,
            WGPUTextureViewDimension_2D },
          { 4, WGPUShaderStage_Fragment, WGPUTextureSampleType_UnfilterableFloat,
            WGPUTextureViewDimension_2D } },
        "SSAOCombineBindGroupLayout"));
  }

  // Follow the global Slang switch, as the other passes of the renderer.
  const bool slang = vtkWebGPUSlangInternals::GetGlobalRequest();
  const char* occlusionSource = vtkWebGPUSlangInternals::GetPassSource(
    self, GetOcclusionProgram(), {}, vtkSSAOPassWGSL, slang, this->OcclusionSlangError, "SSAO");
  const char* combineSource = vtkWebGPUSlangInternals::GetPassSource(
    self, GetCombineProgram(), {}, vtkSSAOPassWGSL, slang, this->CombineSlangError, "SSAOCombine");
  if (!this->OcclusionPipeline || this->OcclusionSource != occlusionSource)
  {
    this->OcclusionPipeline = CreatePipeline(device, occlusionSource, this->OcclusionLayout,
      { OcclusionFormat }, "SSAOOcclusionPipeline", "occlusionMain");
    this->OcclusionSource = occlusionSource;
  }
  // A renderer that does not erase the window, a layer over others or a renderer with Erase off,
  // keeps what the window holds where it draws nothing. Its color texture holds premultiplied
  // colors over transparent black, so the combine blends them over the window. Into the texture
  // of another stage, it replaces the content.
  const bool keepsWindow =
    renderer->Transparent() || !renderer->GetErase() || !wgpuRenderWindow->GetErase();
  const bool blends =
    keepsWindow && destination == wgpuRenderWindow->GetOffscreenColorAttachmentView();
  if (!this->CombinePipeline || this->CombineSource != combineSource ||
    this->CombineFormat != destinationFormat || this->CombineBlends != blends)
  {
    WGPUBlendState over = WGPU_BLEND_STATE_INIT;
    over.color.srcFactor = WGPUBlendFactor_One;
    over.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    over.alpha.srcFactor = WGPUBlendFactor_One;
    over.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    this->CombinePipeline = CreatePipeline(device, combineSource, this->CombineLayout,
      { destinationFormat }, "SSAOCombinePipeline", "combineMain", blends ? &over : nullptr);
    this->CombineSource = combineSource;
    this->CombineFormat = destinationFormat;
    this->CombineBlends = blends;
  }
  if (!this->OcclusionPipeline || !this->CombinePipeline)
  {
    return;
  }

  this->UpdateKernel(wgpuConfiguration);

  // The projection of the renderer's frame, with depth from 0 to 1 as vtkWebGPUCamera.
  vtkNew<vtkMatrix4x4> projection;
  projection->DeepCopy(camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(), 0, 1));
  vtkNew<vtkMatrix4x4> inverseProjection;
  vtkMatrix4x4::Invert(projection, inverseProjection);
  SSAOParameters parameters = {};
  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      parameters.Projection[4 * i + j] = static_cast<float>(projection->GetElement(i, j));
      parameters.InverseProjection[4 * i + j] =
        static_cast<float>(inverseProjection->GetElement(i, j));
    }
  }
  parameters.Viewport[0] = static_cast<float>(originX);
  parameters.Viewport[1] = static_cast<float>(originY);
  parameters.Viewport[2] = static_cast<float>(width);
  parameters.Viewport[3] = static_cast<float>(height);
  parameters.Settings[0] = static_cast<float>(self->Radius);
  parameters.Settings[1] = static_cast<float>(self->Bias);
  parameters.Settings[2] = static_cast<float>(self->IntensityScale);
  parameters.Settings[3] = static_cast<float>(self->IntensityShift);
  parameters.Options[0] = self->KernelSize;
  parameters.Options[1] = camera->GetParallelProjection() ? 1u : 0u;
  parameters.Options[2] = self->Blur ? 1u : 0u;
  // A buffer per resolve: the queue writes them all before it runs the commands of the frame, so
  // the renderers that share this pass cannot share its parameters.
  vtkWebGPU::Buffer parametersBuffer =
    vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(SSAOParameters),
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      "SSAOParameters"));
  wgpuConfiguration->WriteBuffer(parametersBuffer, 0, &parameters, sizeof(parameters));

  WGPUTextureViewDescriptor depthViewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  depthViewDescriptor.aspect = WGPUTextureAspect_DepthOnly;
  depthViewDescriptor.label = WGPUStringView{ "SSAODepthView", WGPU_STRLEN };
  vtkWebGPU::TextureView depthView = vtkWebGPU::TextureView::Acquire(
    wgpuConfiguration->CreateView(depthTexture, depthViewDescriptor));
  WGPUTextureView occlusionView = this->GetOcclusionView(wgpuConfiguration);
  const std::uint64_t kernelSize = 4 * sizeof(float) * this->KernelBufferSize;

  vtkWebGPU::BindGroup occlusionBindGroup = vtkWebGPU::BindGroup::Acquire(
    vtkWebGPUBindGroupInternals::MakeBindGroup(device, this->OcclusionLayout,
      { { 0, depthView.Get() }, { 1, parametersBuffer.Get(), 0, sizeof(SSAOParameters) },
        { 2, this->KernelBuffer.Get(), 0, kernelSize } },
      "SSAOOcclusionBindGroup"));
  vtkWebGPU::BindGroup combineBindGroup = vtkWebGPU::BindGroup::Acquire(
    vtkWebGPUBindGroupInternals::MakeBindGroup(device, this->CombineLayout,
      { { 0, depthView.Get() }, { 1, parametersBuffer.Get(), 0, sizeof(SSAOParameters) },
        { 3, source }, { 4, occlusionView } },
      "SSAOCombineBindGroup"));

  vtkWebGPU::RenderPassEncoder occlusionPass =
    BeginRenderPass(renderer, { occlusionView }, "vtkWebGPUSSAOPass::Occlusion");
  if (!occlusionPass)
  {
    return;
  }
  wgpuRenderPassEncoderSetPipeline(occlusionPass, this->OcclusionPipeline);
  wgpuRenderPassEncoderSetBindGroup(occlusionPass, 0, occlusionBindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(occlusionPass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(occlusionPass);

  vtkWebGPU::RenderPassEncoder combinePass =
    BeginRenderPass(renderer, { destination }, "vtkWebGPUSSAOPass::Combine");
  if (!combinePass)
  {
    return;
  }
  wgpuRenderPassEncoderSetPipeline(combinePass, this->CombinePipeline);
  wgpuRenderPassEncoderSetBindGroup(combinePass, 0, combineBindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(combinePass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(combinePass);
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::vtkInternals::ReleaseGraphicsResources()
{
  this->vtkWebGPUImageProcessingStage::ReleaseGraphicsResources();
  this->OcclusionLayout = vtkWebGPU::BindGroupLayout();
  this->CombineLayout = vtkWebGPU::BindGroupLayout();
  this->OcclusionPipeline = vtkWebGPU::RenderPipeline();
  this->CombinePipeline = vtkWebGPU::RenderPipeline();
  this->OcclusionSource = nullptr;
  this->CombineSource = nullptr;
  this->CombineFormat = WGPUTextureFormat_Undefined;
  this->CombineBlends = false;
  this->KernelBuffer = vtkWebGPU::Buffer();
  this->KernelBufferSize = 0;
  this->OcclusionView = vtkWebGPU::TextureView();
  this->OcclusionTexture = vtkWebGPU::Texture();
  this->OcclusionWidth = 0;
  this->OcclusionHeight = 0;
}

vtkStandardNewMacro(vtkWebGPUSSAOPass);

//------------------------------------------------------------------------------
vtkWebGPUSSAOPass::vtkWebGPUSSAOPass()
  : Internals(new vtkInternals(this))
{
}

//------------------------------------------------------------------------------
vtkWebGPUSSAOPass::~vtkWebGPUSSAOPass() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUSSAOPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::Render(const vtkRenderState* s)
{
  this->NumberOfRenderedProps = 0;
  if (this->DelegatePass == nullptr)
  {
    vtkWarningMacro("no delegate in vtkWebGPUSSAOPass.");
    return;
  }
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(s->GetRenderer());
  if (wgpuRenderer &&
    wgpuRenderer->GetRenderStage() == vtkWebGPURenderer::RenderStageEnum::ConfiguringPasses)
  {
    wgpuRenderer->AddImageProcessingStage(this->Internals.get());
  }
  this->DelegatePass->Render(s);
  this->NumberOfRenderedProps = this->DelegatePass->GetNumberOfRenderedProps();
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAOPass::ReleaseGraphicsResources(vtkWindow* w)
{
  this->Superclass::ReleaseGraphicsResources(w);
  this->Internals->ReleaseGraphicsResources();
}
VTK_ABI_NAMESPACE_END
