// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUToneMappingPass.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUImageProcessingStage.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// Matches the uniforms of the OpenGL implementation: a is the contrast, b the clipping point, c
// the toe speed and d the shoulder.
struct ToneMappingParameters
{
  float Exposure;
  float A;
  float B;
  float C;
  float D;
  float Padding[3];
};

const char* ShaderStart = R"(
struct ToneMappingParameters
{
  exposure: f32,
  a: f32,
  b: f32,
  c: f32,
  d: f32,
}

const acesInputMat = mat3x3<f32>(0.5972782409, 0.0760130499, 0.0284085382,
  0.3545713181, 0.9083220973, 0.1338243154,
  0.0482176639, 0.0156579968, 0.8375684636);
const acesOutputMat = mat3x3<f32>(1.6047539945, -0.1020831870, -0.0032670420,
  -0.5310794927, 1.1081322801, -0.0727552477,
  -0.0736720338, -0.0060518756, 1.0760219533);

@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var<uniform> parameters: ToneMappingParameters;

@fragment
fn fragmentMain(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32>
{
  let pixel = textureLoad(source, vec2<i32>(position.xy), 0);
  let color = pow(max(pixel.rgb, vec3<f32>(0.0)), vec3<f32>(2.2));
)";

const char* ShaderEnd = R"(
  toned = pow(toned, vec3<f32>(1.0 / 2.2));
  return mix(pixel, vec4<f32>(toned, pixel.a), pixel.a);
}
)";

std::string GetOperator(int type, bool useACES)
{
  switch (type)
  {
    case vtkToneMappingPass::Clamp:
      return "  var toned = min(color, vec3<f32>(1.0));\n";
    case vtkToneMappingPass::Reinhard:
      return "  var toned = color / (color + 1.0);\n";
    case vtkToneMappingPass::Exponential:
      return "  var toned = 1.0 - exp(-color * parameters.exposure);\n";
    case vtkToneMappingPass::GenericFilmic:
    {
      std::string source = "  var toned = color * parameters.exposure;\n";
      if (useACES)
      {
        source += "  toned = acesInputMat * toned;\n";
      }
      source += "  toned = pow(toned, vec3<f32>(parameters.a)) /\n"
                "    (pow(toned, vec3<f32>(parameters.a * parameters.d)) * parameters.b +\n"
                "      parameters.c);\n";
      if (useACES)
      {
        source += "  toned = acesOutputMat * toned;\n";
      }
      return source + "  toned = clamp(toned, vec3<f32>(0.0), vec3<f32>(1.0));\n";
    }
    case vtkToneMappingPass::NeutralPBR:
    default:
      // adapted from Khronos reference implementation:
      // https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/pbrNeutral.glsl
      return R"(
  let start_compression = 0.8 - 0.04;
  let desaturation = 0.15;
  let x = min(color.r, min(color.g, color.b));
  let offset = select(0.04, x - 6.25 * x * x, x < 0.08);
  var toned = color - vec3<f32>(offset);
  let peak = max(toned.r, max(toned.g, toned.b));
  if (peak >= start_compression)
  {
    let d = 1.0 - start_compression;
    let new_peak = 1.0 - d * d / (peak + d - start_compression);
    toned *= new_peak / peak;
    let g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    toned = mix(toned, vec3<f32>(new_peak), g);
  }
)";
  }
}
}

class vtkWebGPUToneMappingPass::vtkInternals : public vtkWebGPUImageProcessingStage
{
public:
  vtkInternals(vtkWebGPUToneMappingPass* self)
    : Self(self)
  {
  }

  void Resolve(vtkWebGPURenderer* renderer, WGPUTextureView destination,
    WGPUTextureFormat destinationFormat) override;
  void ReleaseGraphicsResources() override;

  vtkWebGPUToneMappingPass* Self;
  int PipelineType = -1;
  bool PipelineUsesACES = false;
  WGPUTextureFormat PipelineFormat = WGPUTextureFormat_Undefined;
  vtkWebGPU::BindGroupLayout Layout;
  vtkWebGPU::RenderPipeline Pipeline;
  vtkWebGPU::Buffer Parameters;
};

//------------------------------------------------------------------------------
void vtkWebGPUToneMappingPass::vtkInternals::Resolve(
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
  vtkWebGPUToneMappingPass* self = this->Self;

  if (!this->Layout)
  {
    this->Layout = vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { { 0, WGPUShaderStage_Fragment, WGPUTextureSampleType_UnfilterableFloat,
            WGPUTextureViewDimension_2D },
          { 1, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform } },
        "ToneMappingBindGroupLayout"));
    this->Parameters =
      vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(ToneMappingParameters),
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
        "ToneMappingParameters"));
  }
  const bool useACES = self->ToneMappingType == GenericFilmic && self->UseACES;
  if (!this->Pipeline || this->PipelineType != self->ToneMappingType ||
    this->PipelineUsesACES != useACES || this->PipelineFormat != destinationFormat)
  {
    const std::string shaderSource = std::string(GetFullScreenTriangleSource()) + ShaderStart +
      GetOperator(self->ToneMappingType, useACES) + ShaderEnd;
    this->Pipeline = CreatePipeline(
      device, shaderSource, this->Layout, { destinationFormat }, "ToneMappingPipeline");
    this->PipelineType = self->ToneMappingType;
    this->PipelineUsesACES = useACES;
    this->PipelineFormat = destinationFormat;
  }
  if (!this->Pipeline)
  {
    return;
  }

  self->UpdateAnchorCurveGenericFilmic();
  const ToneMappingParameters parameters = { self->Exposure, self->Contrast, self->ClippingPoint,
    self->ToeSpeed, self->Shoulder, { 0.0f, 0.0f, 0.0f } };
  wgpuConfiguration->WriteBuffer(this->Parameters, 0, &parameters, sizeof(parameters));
  vtkWebGPU::BindGroup bindGroup =
    vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(device, this->Layout,
      { { 0, source }, { 1, this->Parameters.Get(), 0, sizeof(parameters) } },
      "ToneMappingBindGroup"));

  vtkWebGPU::RenderPassEncoder pass =
    BeginRenderPass(renderer, { destination }, "vtkWebGPUToneMappingPass::Resolve");
  if (!pass)
  {
    return;
  }
  wgpuRenderPassEncoderSetPipeline(pass, this->Pipeline);
  wgpuRenderPassEncoderSetBindGroup(pass, 0, bindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
}

//------------------------------------------------------------------------------
void vtkWebGPUToneMappingPass::vtkInternals::ReleaseGraphicsResources()
{
  this->vtkWebGPUImageProcessingStage::ReleaseGraphicsResources();
  this->PipelineType = -1;
  this->PipelineUsesACES = false;
  this->PipelineFormat = WGPUTextureFormat_Undefined;
  this->Layout = vtkWebGPU::BindGroupLayout();
  this->Pipeline = vtkWebGPU::RenderPipeline();
  this->Parameters = vtkWebGPU::Buffer();
}

vtkStandardNewMacro(vtkWebGPUToneMappingPass);

//------------------------------------------------------------------------------
vtkWebGPUToneMappingPass::vtkWebGPUToneMappingPass()
  : Internals(new vtkInternals(this))
{
}

//------------------------------------------------------------------------------
vtkWebGPUToneMappingPass::~vtkWebGPUToneMappingPass() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUToneMappingPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUToneMappingPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUToneMappingPass::Render(const vtkRenderState* s)
{
  this->NumberOfRenderedProps = 0;
  if (this->DelegatePass == nullptr)
  {
    vtkWarningMacro("no delegate in vtkWebGPUToneMappingPass.");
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
void vtkWebGPUToneMappingPass::ReleaseGraphicsResources(vtkWindow* w)
{
  this->Superclass::ReleaseGraphicsResources(w);
  this->Internals->ReleaseGraphicsResources();
}
VTK_ABI_NAMESPACE_END
