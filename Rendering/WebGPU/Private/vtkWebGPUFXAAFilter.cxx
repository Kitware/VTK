// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUFXAAFilter.h"

#include "FXAA.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkFXAAOptions.h"
#include "vtkNew.h"
#include "vtkObject.h"
#include "vtkWebGPURenderWindow.h"

#include <cstdint>
#include <utility>

VTK_ABI_NAMESPACE_BEGIN
namespace
{
struct Parameters
{
  float InvTexSize[2];
  float RelativeContrastThreshold;
  float HardContrastThreshold;
  float SubpixelBlendLimit;
  float SubpixelContrastThreshold;
  std::uint32_t EndpointSearchIterations;
  std::uint32_t HighQualityEndpoints;
  std::uint32_t DebugOption;
  std::uint32_t Padding[3] = {};
};
static_assert(sizeof(Parameters) == 48, "FXAA uniform layout must match WGSL");

void CopyOptions(vtkFXAAOptions* source, vtkFXAAOptions* destination)
{
  destination->SetRelativeContrastThreshold(source->GetRelativeContrastThreshold());
  destination->SetHardContrastThreshold(source->GetHardContrastThreshold());
  destination->SetSubpixelBlendLimit(source->GetSubpixelBlendLimit());
  destination->SetSubpixelContrastThreshold(source->GetSubpixelContrastThreshold());
  destination->SetEndpointSearchIterations(source->GetEndpointSearchIterations());
  destination->SetUseHighQualityEndpoints(source->GetUseHighQualityEndpoints());
  destination->SetDebugOptionValue(source->GetDebugOptionValue());
}
}

struct vtkWebGPUFXAAFilter::Internals
{
  vtkWebGPU::Device Device;
  vtkWebGPU::Queue Queue;
  vtkWebGPU::RenderPipeline Pipeline;
  vtkWebGPU::BindGroupLayout Layout;
  vtkWebGPU::BindGroup Group;
  vtkWebGPU::Buffer Uniform;
  vtkWebGPU::Sampler Sampler;
  vtkWebGPU::Texture Input;
  vtkWebGPU::TextureView InputView;
  vtkNew<vtkFXAAOptions> Options;
  int Width = 0;
  int Height = 0;
  WGPUTextureFormat Format = WGPUTextureFormat_Undefined;

  bool Initialize(WGPUDevice device, WGPUTextureFormat format)
  {
    this->Device = vtkWebGPU::Device::Reference(device);
    this->Queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(device));
    auto module = vtkWebGPU::ShaderModule::Acquire(
      vtkWebGPUShaderModuleInternals::CreateFromWGSL(device, FXAA));
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "FXAA", WGPU_STRLEN };
    descriptor.vertex.module = module;
    descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
    descriptor.fragment = &fragment;
    this->Pipeline =
      vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &descriptor));
    if (!this->Pipeline)
    {
      return false;
    }
    this->Layout =
      vtkWebGPU::BindGroupLayout::Acquire(wgpuRenderPipelineGetBindGroupLayout(this->Pipeline, 0));
    WGPUBufferDescriptor buffer = WGPU_BUFFER_DESCRIPTOR_INIT;
    buffer.label = WGPUStringView{ "FXAA options", WGPU_STRLEN };
    buffer.size = sizeof(Parameters);
    buffer.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    this->Uniform = vtkWebGPU::Buffer::Acquire(wgpuDeviceCreateBuffer(device, &buffer));
    WGPUSamplerDescriptor sampler = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sampler.label = WGPUStringView{ "FXAA linear sampler", WGPU_STRLEN };
    sampler.addressModeU = WGPUAddressMode_ClampToEdge;
    sampler.addressModeV = WGPUAddressMode_ClampToEdge;
    sampler.addressModeW = WGPUAddressMode_ClampToEdge;
    sampler.magFilter = WGPUFilterMode_Linear;
    sampler.minFilter = WGPUFilterMode_Linear;
    sampler.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    this->Sampler = vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(device, &sampler));
    this->Format = format;
    return this->Uniform && this->Sampler && this->Layout;
  }

  bool Resize(int width, int height)
  {
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(this->Device, &limits) != WGPUStatus_Success ||
      width > static_cast<int>(limits.maxTextureDimension2D) ||
      height > static_cast<int>(limits.maxTextureDimension2D))
    {
      return false;
    }
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "FXAA input", WGPU_STRLEN };
    descriptor.size.width = width;
    descriptor.size.height = height;
    descriptor.size.depthOrArrayLayers = 1;
    descriptor.format = this->Format;
    descriptor.usage = WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
    auto input = vtkWebGPU::Texture::Acquire(wgpuDeviceCreateTexture(this->Device, &descriptor));
    if (!input)
    {
      return false;
    }
    auto inputView = vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(input, nullptr));
    if (!inputView)
    {
      return false;
    }
    auto group = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(this->Device, this->Layout,
        { { 0, this->Uniform }, { 1, inputView }, { 2, this->Sampler } }, "FXAA input"));
    if (!group)
    {
      return false;
    }
    this->Input = std::move(input);
    this->InputView = std::move(inputView);
    this->Group = std::move(group);
    this->Width = width;
    this->Height = height;
    return true;
  }
};

vtkWebGPUFXAAFilter::vtkWebGPUFXAAFilter()
  : Internal(new Internals)
{
}

vtkWebGPUFXAAFilter::~vtkWebGPUFXAAFilter() = default;

void vtkWebGPUFXAAFilter::ReleaseGraphicsResources()
{
  auto replacement = std::make_unique<Internals>();
  CopyOptions(this->Internal->Options, replacement->Options);
  this->Internal = std::move(replacement);
}

bool vtkWebGPUFXAAFilter::Execute(
  vtkWebGPURenderWindow* window, const int origin[2], const int size[2], vtkFXAAOptions* options)
{
  if (window == nullptr || window->GetDevice() == nullptr || size[0] <= 0 || size[1] <= 0 ||
    origin[0] < 0 || origin[1] < 0 || window->ColorAttachment.Texture == nullptr)
  {
    return false;
  }
  auto source = window->ColorAttachment.Texture;
  if (static_cast<std::uint64_t>(origin[0]) + size[0] > wgpuTextureGetWidth(source) ||
    static_cast<std::uint64_t>(origin[1]) + size[1] > wgpuTextureGetHeight(source))
  {
    return false;
  }
  const auto device = window->GetDevice();
  const auto format = window->GetOffscreenColorTextureFormat();
  if (this->Internal->Device.Get() != device || this->Internal->Format != format)
  {
    this->ReleaseGraphicsResources();
    if (!this->Internal->Initialize(device, format))
    {
      this->ReleaseGraphicsResources();
      vtkGenericWarningMacro("Could not initialize the FXAA pipeline.");
      return false;
    }
  }
  auto& impl = *this->Internal;
  if ((impl.Width != size[0] || impl.Height != size[1]) && !impl.Resize(size[0], size[1]))
  {
    vtkGenericWarningMacro("Could not allocate the FXAA input texture.");
    return false;
  }
  if (options != nullptr)
  {
    CopyOptions(options, impl.Options);
  }
  auto* configuration = impl.Options.GetPointer();
  const Parameters parameters{ { 1.0f / size[0], 1.0f / size[1] },
    configuration->GetRelativeContrastThreshold(), configuration->GetHardContrastThreshold(),
    configuration->GetSubpixelBlendLimit(), configuration->GetSubpixelContrastThreshold(),
    static_cast<std::uint32_t>(configuration->GetEndpointSearchIterations()),
    configuration->GetUseHighQualityEndpoints() ? 1u : 0u,
    static_cast<std::uint32_t>(configuration->GetDebugOptionValue()) };
  wgpuQueueWriteBuffer(impl.Queue, impl.Uniform, 0, &parameters, sizeof(parameters));

  WGPUCommandEncoderDescriptor descriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "FXAA", WGPU_STRLEN };
  auto encoder =
    vtkWebGPU::CommandEncoder::Acquire(wgpuDeviceCreateCommandEncoder(device, &descriptor));
  WGPUTexelCopyTextureInfo input = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  input.texture = source;
  input.origin.x = origin[0];
  input.origin.y = origin[1];
  WGPUTexelCopyTextureInfo output = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  output.texture = impl.Input;
  WGPUExtent3D extent = { static_cast<std::uint32_t>(size[0]), static_cast<std::uint32_t>(size[1]),
    1 };
  wgpuCommandEncoderCopyTextureToTexture(encoder, &input, &output, &extent);

  WGPURenderPassColorAttachment attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  attachment.view = window->GetOffscreenColorAttachmentView();
  attachment.loadOp = WGPULoadOp_Load;
  attachment.storeOp = WGPUStoreOp_Store;
  WGPURenderPassDescriptor passDescriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  passDescriptor.label = WGPUStringView{ "FXAA", WGPU_STRLEN };
  passDescriptor.colorAttachmentCount = 1;
  passDescriptor.colorAttachments = &attachment;
  auto pass = vtkWebGPU::RenderPassEncoder::Acquire(
    wgpuCommandEncoderBeginRenderPass(encoder, &passDescriptor));
  wgpuRenderPassEncoderSetPipeline(pass, impl.Pipeline);
  wgpuRenderPassEncoderSetBindGroup(pass, 0, impl.Group, 0, nullptr);
  wgpuRenderPassEncoderSetViewport(pass, origin[0], origin[1], size[0], size[1], 0.0f, 1.0f);
  wgpuRenderPassEncoderSetScissorRect(pass, origin[0], origin[1], size[0], size[1]);
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
  auto commands = vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(encoder, nullptr));
  WGPUCommandBuffer commandBuffer = commands;
  window->FlushCommandBuffers(1, &commandBuffer);
  return true;
}
VTK_ABI_NAMESPACE_END
