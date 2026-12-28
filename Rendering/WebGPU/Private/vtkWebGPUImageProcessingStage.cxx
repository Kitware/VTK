// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUImageProcessingStage.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
vtkWebGPUImageProcessingStage::~vtkWebGPUImageProcessingStage() = default;

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPUImageProcessingStage::GetColorTextureView(vtkWebGPURenderer* renderer)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (!wgpuRenderWindow)
  {
    return nullptr;
  }
  const int* size = wgpuRenderWindow->GetActualSize();
  const auto width = static_cast<std::uint32_t>(std::max(1, size[0]));
  const auto height = static_cast<std::uint32_t>(std::max(1, size[1]));
  if (this->View && width == this->Width && height == this->Height)
  {
    return this->View;
  }
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  const WGPUTextureFormat format = this->GetColorTextureFormat();
  this->Texture = vtkWebGPU::Texture::Acquire(
    wgpuConfiguration->CreateTexture({ width, height, 1 }, WGPUTextureDimension_2D, format,
      static_cast<WGPUTextureUsage>(
        WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding),
      1, "ImageProcessingColorTexture"));
  this->View = vtkWebGPU::TextureView::Acquire(
    wgpuConfiguration->CreateView(this->Texture, WGPUTextureViewDimension_2D, WGPUTextureAspect_All,
      format, 0, 1, "ImageProcessingColorTextureView"));
  this->Width = width;
  this->Height = height;
  return this->View;
}

//------------------------------------------------------------------------------
void vtkWebGPUImageProcessingStage::ReleaseGraphicsResources()
{
  this->View = vtkWebGPU::TextureView();
  this->Texture = vtkWebGPU::Texture();
  this->Width = 0;
  this->Height = 0;
}

//------------------------------------------------------------------------------
const char* vtkWebGPUImageProcessingStage::GetFullScreenTriangleSource()
{
  return R"(
@vertex
fn vertexMain(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32>
{
  let uv = vec2<f32>(f32((index << 1u) & 2u), f32(index & 2u));
  return vec4<f32>(uv * 2.0 - 1.0, 0.0, 1.0);
}
)";
}

//------------------------------------------------------------------------------
vtkWebGPU::RenderPipeline vtkWebGPUImageProcessingStage::CreatePipeline(WGPUDevice device,
  const std::string& source, WGPUBindGroupLayout layout,
  std::initializer_list<WGPUTextureFormat> formats, const char* label,
  const char* fragmentEntryPoint, const WGPUBlendState* blend)
{
  WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  layoutDescriptor.label = WGPUStringView{ label, WGPU_STRLEN };
  layoutDescriptor.bindGroupLayoutCount = 1;
  layoutDescriptor.bindGroupLayouts = &layout;
  vtkWebGPU::PipelineLayout pipelineLayout =
    vtkWebGPU::PipelineLayout::Acquire(wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));
  vtkWebGPU::ShaderModule module = vtkWebGPU::ShaderModule::Acquire(
    vtkWebGPUShaderModuleInternals::CreateFromWGSL(device, source));

  std::vector<WGPUColorTargetState> targets;
  for (WGPUTextureFormat format : formats)
  {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format;
    target.blend = blend;
    targets.push_back(target);
  }
  WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
  fragment.module = module;
  fragment.entryPoint = WGPUStringView{ fragmentEntryPoint, WGPU_STRLEN };
  fragment.targetCount = targets.size();
  fragment.targets = targets.data();
  WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
  descriptor.layout = pipelineLayout;
  descriptor.vertex.module = module;
  descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  descriptor.fragment = &fragment;
  return vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &descriptor));
}

//------------------------------------------------------------------------------
vtkWebGPU::RenderPassEncoder vtkWebGPUImageProcessingStage::BeginRenderPass(
  vtkWebGPURenderer* renderer, std::initializer_list<WGPUTextureView> attachments,
  const char* label)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  int width, height, originX, originY;
  renderer->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  if (!wgpuRenderWindow || width <= 0 || height <= 0)
  {
    return {};
  }
  originY = wgpuRenderWindow->GetActualSize()[1] - originY - height;

  std::vector<WGPURenderPassColorAttachment> colorAttachments;
  for (WGPUTextureView view : attachments)
  {
    WGPURenderPassColorAttachment attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    attachment.view = view;
    attachment.loadOp = WGPULoadOp_Load;
    attachment.storeOp = WGPUStoreOp_Store;
    colorAttachments.push_back(attachment);
  }
  WGPURenderPassDescriptor passDescriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  passDescriptor.label = WGPUStringView{ label, WGPU_STRLEN };
  passDescriptor.colorAttachmentCount = colorAttachments.size();
  passDescriptor.colorAttachments = colorAttachments.data();
  vtkWebGPU::RenderPassEncoder pass =
    vtkWebGPU::RenderPassEncoder::Acquire(wgpuRenderWindow->NewRenderPass(passDescriptor));
  wgpuRenderPassEncoderSetViewport(pass, static_cast<float>(originX), static_cast<float>(originY),
    static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f);
  wgpuRenderPassEncoderSetScissorRect(pass, static_cast<std::uint32_t>(originX),
    static_cast<std::uint32_t>(originY), static_cast<std::uint32_t>(width),
    static_cast<std::uint32_t>(height));
  return pass;
}

VTK_ABI_NAMESPACE_END
