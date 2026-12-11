// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUHexagonalBokehBlurPass.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUImageProcessingStage.h"
#include "vtkLogger.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cstdint>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
constexpr WGPUTextureFormat BlurTextureFormat = WGPUTextureFormat_RGBA16Float;

struct BlurParameters
{
  float InverseSize[2];
  float CircleOfConfusion;
  float Step;
  float ViewportMin[2];
  float ViewportMax[2];
};

// The same blur function as the OpenGL implementation.
const char* BlurFunctionSource = R"(
struct BlurParameters
{
  inverse_size: vec2<f32>,
  coc: f32,
  step: f32,
  viewport_min: vec2<f32>,
  viewport_max: vec2<f32>,
}

const PI: f32 = 3.14159265359;

@group(0) @binding(0) var<uniform> parameters: BlurParameters;
@group(0) @binding(1) var blur_sampler: sampler;

// The textures are upside down compared to OpenGL, so the angles go clockwise.
fn blurDirection(angle: f32) -> vec2<f32>
{
  return vec2<f32>(cos(angle), -sin(angle));
}

fn blurTexture(source: texture_2d<f32>, uv: vec2<f32>, direction: vec2<f32>) -> vec3<f32>
{
  var color = vec3<f32>(0.0);
  var acc = 0.0;

  // fix for the Y shape artifacts
  let start = uv + 0.5 * parameters.inverse_size * direction;

  for (var i = 0.0; i < 1.0; i += parameters.step)
  {
    let offset = i * parameters.coc * direction * parameters.inverse_size;
    // The textures are as large as the window, but only the viewport of the renderer holds its
    // image. Clamping to it matches the OpenGL textures, which are as large as the viewport.
    let coordinates = clamp(start + offset, parameters.viewport_min, parameters.viewport_max);
    color += textureSampleLevel(source, blur_sampler, coordinates, 0.0).rgb;
    acc += 1.0;
  }

  return color / acc;
}
)";

// First pass: blur vertically and diagonally the input to produce two outputs.
const char* DirectionalBlurSource = R"(
@group(0) @binding(2) var source: texture_2d<f32>;

struct DirectionalOutput
{
  @location(0) vertical: vec4<f32>,
  @location(1) diagonal: vec4<f32>,
}

@fragment
fn fragmentMain(@builtin(position) position: vec4<f32>) -> DirectionalOutput
{
  let uv = position.xy * parameters.inverse_size;
  let color1 = blurTexture(source, uv, blurDirection(PI / 2.0));
  let color2 = blurTexture(source, uv, blurDirection(-PI / 6.0));
  var output: DirectionalOutput;
  output.vertical = vec4<f32>(color1, 1.0);
  output.diagonal = vec4<f32>(color1 + color2, 1.0);
  return output;
}
)";

// Second pass: combine and blur the two inputs to get the final result.
const char* RhomboidBlurSource = R"(
@group(0) @binding(2) var vertical_blur: texture_2d<f32>;
@group(0) @binding(3) var diagonal_blur: texture_2d<f32>;

@fragment
fn fragmentMain(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32>
{
  let uv = position.xy * parameters.inverse_size;
  let color1 = blurTexture(vertical_blur, uv, blurDirection(-PI / 6.0));
  let color2 = blurTexture(diagonal_blur, uv, blurDirection(-5.0 * PI / 6.0));
  return vec4<f32>((color1 + color2) / 3.0, 1.0);
}
)";
}

class vtkWebGPUHexagonalBokehBlurPass::vtkInternals : public vtkWebGPUImageProcessingStage
{
public:
  vtkInternals(vtkWebGPUHexagonalBokehBlurPass* self)
    : Self(self)
  {
  }

  void Resolve(vtkWebGPURenderer* renderer, WGPUTextureView destination,
    WGPUTextureFormat destinationFormat) override;
  void ReleaseGraphicsResources() override;

  vtkWebGPUHexagonalBokehBlurPass* Self;
  vtkWebGPU::Sampler Sampler;
  vtkWebGPU::BindGroupLayout DirectionalLayout;
  vtkWebGPU::RenderPipeline DirectionalPipeline;
  vtkWebGPU::BindGroupLayout RhomboidLayout;
  vtkWebGPU::RenderPipeline RhomboidPipeline;
  WGPUTextureFormat RhomboidFormat = WGPUTextureFormat_Undefined;
  std::uint32_t BlurWidth = 0;
  std::uint32_t BlurHeight = 0;
  vtkWebGPU::Texture VerticalBlurTexture;
  vtkWebGPU::TextureView VerticalBlurView;
  vtkWebGPU::Texture DiagonalBlurTexture;
  vtkWebGPU::TextureView DiagonalBlurView;
};

//------------------------------------------------------------------------------
void vtkWebGPUHexagonalBokehBlurPass::vtkInternals::Resolve(
  vtkWebGPURenderer* renderer, WGPUTextureView destination, WGPUTextureFormat destinationFormat)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  WGPUTextureView source = this->GetColorTextureView(renderer);
  if (!wgpuRenderWindow || !source)
  {
    return;
  }
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  WGPUDevice device = wgpuConfiguration->GetDevice();

  using Entry = vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper;
  constexpr auto fragment = WGPUShaderStage_Fragment;
  if (!this->Sampler)
  {
    WGPUSamplerDescriptor samplerDescriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    samplerDescriptor.label = WGPUStringView{ "HexagonalBokehBlurSampler", WGPU_STRLEN };
    samplerDescriptor.magFilter = WGPUFilterMode_Linear;
    samplerDescriptor.minFilter = WGPUFilterMode_Linear;
    this->Sampler =
      vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(device, &samplerDescriptor));
    this->DirectionalLayout = vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { Entry{ 0, fragment, WGPUBufferBindingType_Uniform },
          Entry{ 1, fragment, WGPUSamplerBindingType_Filtering },
          Entry{ 2, fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D } },
        "HexagonalBokehBlurDirectionalLayout"));
    this->RhomboidLayout = vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { Entry{ 0, fragment, WGPUBufferBindingType_Uniform },
          Entry{ 1, fragment, WGPUSamplerBindingType_Filtering },
          Entry{ 2, fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D },
          Entry{ 3, fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D } },
        "HexagonalBokehBlurRhomboidLayout"));
    this->DirectionalPipeline = CreatePipeline(device,
      std::string(GetFullScreenTriangleSource()) + BlurFunctionSource + DirectionalBlurSource,
      this->DirectionalLayout, { BlurTextureFormat, BlurTextureFormat },
      "HexagonalBokehBlurDirectionalPipeline");
  }
  if (!this->RhomboidPipeline || this->RhomboidFormat != destinationFormat)
  {
    this->RhomboidPipeline = CreatePipeline(device,
      std::string(GetFullScreenTriangleSource()) + BlurFunctionSource + RhomboidBlurSource,
      this->RhomboidLayout, { destinationFormat }, "HexagonalBokehBlurRhomboidPipeline");
    this->RhomboidFormat = destinationFormat;
  }
  if (!this->DirectionalPipeline || !this->RhomboidPipeline)
  {
    return;
  }
  if (!this->VerticalBlurView || this->BlurWidth != this->Width || this->BlurHeight != this->Height)
  {
    const auto usage = static_cast<WGPUTextureUsage>(
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
    this->VerticalBlurTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture({ this->Width, this->Height, 1 },
        WGPUTextureDimension_2D, BlurTextureFormat, usage, 1, "HexagonalBokehBlurVerticalTexture"));
    this->VerticalBlurView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(this->VerticalBlurTexture, WGPUTextureViewDimension_2D,
        WGPUTextureAspect_All, BlurTextureFormat, 0, 1, "HexagonalBokehBlurVerticalView"));
    this->DiagonalBlurTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture({ this->Width, this->Height, 1 },
        WGPUTextureDimension_2D, BlurTextureFormat, usage, 1, "HexagonalBokehBlurDiagonalTexture"));
    this->DiagonalBlurView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(this->DiagonalBlurTexture, WGPUTextureViewDimension_2D,
        WGPUTextureAspect_All, BlurTextureFormat, 0, 1, "HexagonalBokehBlurDiagonalView"));
    this->BlurWidth = this->Width;
    this->BlurHeight = this->Height;
  }

  // Ensure the value is above 0
  if (this->Self->CircleOfConfusionRadius < 0.0f)
  {
    vtkLogF(
      WARNING, "Circle of confusion radius should be a positive value. Clamping value to 0.0.");
  }
  const float coc = std::max(this->Self->CircleOfConfusionRadius, 0.0f);

  int width, height, originX, originY;
  renderer->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  originY = wgpuRenderWindow->GetActualSize()[1] - originY - height;
  const float inverseWidth = 1.0f / static_cast<float>(this->Width);
  const float inverseHeight = 1.0f / static_cast<float>(this->Height);
  // Extrapolate from `step = 0.1` for `coc = 20`, but ensure at least 4 iterations for small
  // values, as the OpenGL implementation does.
  const BlurParameters parameters = { { inverseWidth, inverseHeight }, coc,
    2.0f / std::max(coc, 8.0f),
    { (static_cast<float>(originX) + 0.5f) * inverseWidth,
      (static_cast<float>(originY) + 0.5f) * inverseHeight },
    { (static_cast<float>(originX + width) - 0.5f) * inverseWidth,
      (static_cast<float>(originY + height) - 0.5f) * inverseHeight } };
  // A buffer per call, as a pass may be resolved for several renderers before the commands are
  // submitted.
  vtkWebGPU::Buffer parametersBuffer =
    vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(parameters),
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      "HexagonalBokehBlurParameters"));
  wgpuConfiguration->WriteBuffer(parametersBuffer, 0, &parameters, sizeof(parameters));

  using Binding = vtkWebGPUBindGroupInternals::BindingInitializationHelper;
  {
    vtkWebGPU::BindGroup bindGroup = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(device, this->DirectionalLayout,
        { Binding{ 0, parametersBuffer.Get(), 0, sizeof(parameters) },
          Binding{ 1, this->Sampler.Get() }, Binding{ 2, source } },
        "HexagonalBokehBlurDirectionalBindGroup"));
    vtkWebGPU::RenderPassEncoder pass =
      BeginRenderPass(renderer, { this->VerticalBlurView, this->DiagonalBlurView },
        "vtkWebGPUHexagonalBokehBlurPass::DirectionalBlur");
    if (!pass)
    {
      return;
    }
    wgpuRenderPassEncoderSetPipeline(pass, this->DirectionalPipeline);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, bindGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
  }
  {
    vtkWebGPU::BindGroup bindGroup = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(device, this->RhomboidLayout,
        { Binding{ 0, parametersBuffer.Get(), 0, sizeof(parameters) },
          Binding{ 1, this->Sampler.Get() }, Binding{ 2, this->VerticalBlurView.Get() },
          Binding{ 3, this->DiagonalBlurView.Get() } },
        "HexagonalBokehBlurRhomboidBindGroup"));
    vtkWebGPU::RenderPassEncoder pass =
      BeginRenderPass(renderer, { destination }, "vtkWebGPUHexagonalBokehBlurPass::RhomboidBlur");
    if (!pass)
    {
      return;
    }
    wgpuRenderPassEncoderSetPipeline(pass, this->RhomboidPipeline);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, bindGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUHexagonalBokehBlurPass::vtkInternals::ReleaseGraphicsResources()
{
  this->vtkWebGPUImageProcessingStage::ReleaseGraphicsResources();
  this->Sampler = vtkWebGPU::Sampler();
  this->DirectionalLayout = vtkWebGPU::BindGroupLayout();
  this->DirectionalPipeline = vtkWebGPU::RenderPipeline();
  this->RhomboidLayout = vtkWebGPU::BindGroupLayout();
  this->RhomboidPipeline = vtkWebGPU::RenderPipeline();
  this->RhomboidFormat = WGPUTextureFormat_Undefined;
  this->BlurWidth = 0;
  this->BlurHeight = 0;
  this->VerticalBlurView = vtkWebGPU::TextureView();
  this->VerticalBlurTexture = vtkWebGPU::Texture();
  this->DiagonalBlurView = vtkWebGPU::TextureView();
  this->DiagonalBlurTexture = vtkWebGPU::Texture();
}

vtkStandardNewMacro(vtkWebGPUHexagonalBokehBlurPass);

//------------------------------------------------------------------------------
vtkWebGPUHexagonalBokehBlurPass::vtkWebGPUHexagonalBokehBlurPass()
  : Internals(new vtkInternals(this))
{
}

//------------------------------------------------------------------------------
vtkWebGPUHexagonalBokehBlurPass::~vtkWebGPUHexagonalBokehBlurPass() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUHexagonalBokehBlurPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUHexagonalBokehBlurPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUHexagonalBokehBlurPass::Render(const vtkRenderState* s)
{
  this->NumberOfRenderedProps = 0;
  if (this->DelegatePass == nullptr)
  {
    vtkWarningMacro("no delegate in vtkWebGPUHexagonalBokehBlurPass.");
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
void vtkWebGPUHexagonalBokehBlurPass::ReleaseGraphicsResources(vtkWindow* w)
{
  this->Superclass::ReleaseGraphicsResources(w);
  this->Internals->ReleaseGraphicsResources();
}
VTK_ABI_NAMESPACE_END
