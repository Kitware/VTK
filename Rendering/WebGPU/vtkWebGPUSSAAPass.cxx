// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkWebGPUSSAAPass.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtk_wgpu.h"

#include "vtkSSAAPassFSWGSL.h"

VTK_ABI_NAMESPACE_BEGIN

namespace
{
struct SSAAOffsets
{
  float widthOffset;
  float heightOffset;
};
}

class vtkWebGPUSSAAPass::vtkInternals
{
public:
  int Width = 0;
  int Height = 0;
  // Format of the color textures and of the color target of the pipelines.
  WGPUTextureFormat ColorFormat = WGPUTextureFormat_Undefined;

  vtkWebGPU::TextureView FullColorTextureView;
  vtkWebGPU::TextureView FullIDTextureView;
  vtkWebGPU::TextureView FullDepthTextureView;
  vtkWebGPU::TextureView FullDepthOnlyView;
  vtkWebGPU::Texture FullColorTexture;
  vtkWebGPU::Texture FullIDTexture;
  vtkWebGPU::Texture FullDepthTexture;
  vtkWebGPU::TextureView HalfColorTextureView;
  vtkWebGPU::TextureView HalfIDTextureView;
  vtkWebGPU::TextureView HalfDepthTextureView;
  vtkWebGPU::Texture HalfColorTexture;
  vtkWebGPU::Texture HalfIDTexture;
  vtkWebGPU::Texture HalfDepthTexture;
  vtkWebGPU::Buffer Buffer1;
  vtkWebGPU::Buffer Buffer2;
  vtkWebGPU::BindGroupLayout Layout;
  vtkWebGPU::BindGroup BindGroup1;
  vtkWebGPU::BindGroup BindGroup2;
  vtkWebGPU::Sampler Sampler;
  vtkWebGPU::RenderPipeline Pipeline1;
  vtkWebGPU::RenderPipeline Pipeline2;
};

vtkStandardNewMacro(vtkWebGPUSSAAPass);

//------------------------------------------------------------------------------
vtkWebGPUSSAAPass::vtkWebGPUSSAAPass()
  : Internals(new vtkInternals())
{
}

//------------------------------------------------------------------------------
vtkWebGPUSSAAPass::~vtkWebGPUSSAAPass() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUSSAAPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUSSAAPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
// Description:
// Perform rendering according to a render state \p s.
// \pre s_exists: s!=0
void vtkWebGPUSSAAPass::Render(const vtkRenderState* s)
{
  this->NumberOfRenderedProps = 0;
  vtkWebGPURenderer* ren = vtkWebGPURenderer::SafeDownCast(s->GetRenderer());
  vtkWebGPURenderWindow* rw = vtkWebGPURenderWindow::SafeDownCast(ren->GetRenderWindow());
  auto& internals = *this->Internals;

  if (this->DelegatePass == nullptr)
  {
    vtkWarningMacro(<< " no delegate.");
    return;
  }

  int width, height, originX, originY;
  ren->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  originY = rw->GetActualSize()[1] - originY - height;

  int modifiedWidth = width * sqrt(5.0);
  int modifiedHeight = height * sqrt(5.0);

  if (ren->GetRenderStage() == vtkWebGPURenderer::RenderStageEnum::ConfiguringPasses)
  {
    // The delegate draws at the supersampled size, so the deep framebuffer has to cover it.
    ren->SetDeepFramebufferSize(modifiedWidth, modifiedHeight);
  }

  auto rpassEncoder = ren->GetRenderPassEncoder();
  if (rpassEncoder)
  {
    vtkErrorMacro("renderer's render pass encoder should be null.");
    return;
  }

  auto device = rw->GetDevice();
  auto wgpuConfiguration = rw->GetWGPUConfiguration();

  // Set up offset buffers
  if (width != internals.Width)
  {
    if (!internals.Buffer1)
    {
      internals.Buffer1 =
        vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(SSAAOffsets),
          WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "SSAAOffsets"));
    }
    SSAAOffsets offsets;
    offsets.widthOffset = 0.375 / width;
    offsets.heightOffset = 0;
    wgpuConfiguration->WriteBuffer(internals.Buffer1, 0, &offsets, sizeof(offsets), "SSAAOffsets");
  }
  if (height != internals.Height)
  {
    if (!internals.Buffer2)
    {
      internals.Buffer2 =
        vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(SSAAOffsets),
          WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "SSAAOffsets2"));
    }
    SSAAOffsets offsets;
    offsets.widthOffset = 0;
    offsets.heightOffset = 0.375 / height;
    wgpuConfiguration->WriteBuffer(internals.Buffer2, 0, &offsets, sizeof(offsets), "SSAAOffsets2");
  }

  if (!internals.Sampler)
  {
    WGPUSamplerDescriptor sampleDescriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sampleDescriptor.addressModeU = WGPUAddressMode_ClampToEdge;
    sampleDescriptor.addressModeV = WGPUAddressMode_ClampToEdge;
    sampleDescriptor.addressModeW = WGPUAddressMode_ClampToEdge;
    sampleDescriptor.magFilter = WGPUFilterMode_Linear;
    sampleDescriptor.minFilter = WGPUFilterMode_Linear;

    internals.Sampler =
      vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(device, &sampleDescriptor));
  }

  if (!internals.Layout)
  {
    WGPUBindGroupLayoutDescriptor bglDesc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bglDesc.entryCount = 5;
    std::vector<WGPUBindGroupLayoutEntry> layoutEntries(5);
    for (auto& entry : layoutEntries)
    {
      entry = {};
    }
    layoutEntries[0].binding = 0;
    layoutEntries[0].visibility = WGPUShaderStage_Fragment;
    layoutEntries[0].texture.sampleType = WGPUTextureSampleType_Float;
    layoutEntries[0].texture.viewDimension = WGPUTextureViewDimension_2D;

    layoutEntries[1].binding = 1;
    layoutEntries[1].visibility = WGPUShaderStage_Fragment;
    layoutEntries[1].texture.sampleType = WGPUTextureSampleType_Uint;
    layoutEntries[1].texture.viewDimension = WGPUTextureViewDimension_2D;

    layoutEntries[2].binding = 2;
    layoutEntries[2].visibility = WGPUShaderStage_Fragment;
    layoutEntries[2].texture.sampleType = WGPUTextureSampleType_Depth;
    layoutEntries[2].texture.viewDimension = WGPUTextureViewDimension_2D;

    layoutEntries[3].binding = 3;
    layoutEntries[3].visibility = WGPUShaderStage_Fragment;
    layoutEntries[3].buffer.type = WGPUBufferBindingType_Uniform;

    layoutEntries[4].binding = 4;
    layoutEntries[4].visibility = WGPUShaderStage_Fragment;
    layoutEntries[4].sampler.type = WGPUSamplerBindingType_Filtering;
    layoutEntries[4].sampler.nextInChain = nullptr;
    bglDesc.entries = layoutEntries.data();
    bglDesc.label = WGPUStringView{ "WebGPUSSAAPassBindGroupLayout", WGPU_STRLEN };

    internals.Layout =
      vtkWebGPU::BindGroupLayout::Acquire(wgpuDeviceCreateBindGroupLayout(device, &bglDesc));
  }

  // The color textures take the format of the renderer's color texture, so that colors above 1
  // reach a tone mapping pass.
  const WGPUTextureFormat colorFormat = ren->GetColorTextureFormat();
  if (colorFormat != internals.ColorFormat)
  {
    internals.FullColorTextureView = vtkWebGPU::TextureView();
    internals.Pipeline1 = vtkWebGPU::RenderPipeline();
    internals.Pipeline2 = vtkWebGPU::RenderPipeline();
    internals.ColorFormat = colorFormat;
  }
  if (!internals.FullColorTextureView || width != internals.Width || height != internals.Height)
  {
    // Need to rebuild textures and views
    internals.Width = width;
    internals.Height = height;

    // Set up upscaled textures and views
    WGPUTextureDescriptor textureDesc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    textureDesc.dimension = WGPUTextureDimension::WGPUTextureDimension_2D;
    textureDesc.size.width = modifiedWidth;
    textureDesc.size.height = modifiedHeight;
    textureDesc.format = colorFormat;
    textureDesc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;

    internals.FullColorTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    WGPUTextureViewDescriptor textureViewDesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    textureViewDesc.dimension = WGPUTextureViewDimension_2D;
    textureViewDesc.format = textureDesc.format;
    textureViewDesc.baseMipLevel = 0;
    textureViewDesc.mipLevelCount = 1;
    textureViewDesc.baseArrayLayer = 0;
    textureViewDesc.arrayLayerCount = 1;
    internals.FullColorTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.FullColorTexture, textureViewDesc));

    textureDesc.format = rw->GetPreferredSelectorIdsTextureFormat();
    internals.FullIDTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    textureViewDesc.format = textureDesc.format;
    internals.FullIDTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.FullIDTexture, textureViewDesc));

    textureDesc.format = WGPUTextureFormat_Depth24PlusStencil8;
    internals.FullDepthTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    textureViewDesc.format = textureDesc.format;
    internals.FullDepthTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.FullDepthTexture, textureViewDesc));

    textureViewDesc.format = WGPUTextureFormat_Depth24Plus;
    textureViewDesc.aspect = WGPUTextureAspect_DepthOnly;
    internals.FullDepthOnlyView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.FullDepthTexture, textureViewDesc));

    // Set up half-size textures and views
    textureDesc.size.width = width;
    textureDesc.size.height = modifiedHeight;
    textureViewDesc.aspect = WGPUTextureAspect_All;
    textureDesc.format = colorFormat;
    internals.HalfColorTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    textureViewDesc.format = textureDesc.format;
    internals.HalfColorTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.HalfColorTexture, textureViewDesc));

    textureDesc.format = rw->GetPreferredSelectorIdsTextureFormat();
    internals.HalfIDTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    textureViewDesc.format = textureDesc.format;
    internals.HalfIDTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.HalfIDTexture, textureViewDesc));

    textureDesc.format = WGPUTextureFormat_Depth24Plus;
    internals.HalfDepthTexture =
      vtkWebGPU::Texture::Acquire(wgpuConfiguration->CreateTexture(textureDesc));
    textureViewDesc.format = textureDesc.format;
    textureViewDesc.aspect = WGPUTextureAspect_DepthOnly;
    internals.HalfDepthTextureView = vtkWebGPU::TextureView::Acquire(
      wgpuConfiguration->CreateView(internals.HalfDepthTexture, textureViewDesc));

    internals.BindGroup1 = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(device, internals.Layout,
        { { 0, internals.FullColorTextureView }, { 1, internals.FullIDTextureView },
          { 2, internals.FullDepthOnlyView }, { 3, internals.Buffer1, 0, sizeof(SSAAOffsets) },
          { 4, internals.Sampler } },
        "SSAABindGroup1"));

    internals.BindGroup2 = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(device, internals.Layout,
        { { 0, internals.HalfColorTextureView }, { 1, internals.HalfIDTextureView },
          { 2, internals.HalfDepthTextureView }, { 3, internals.Buffer2, 0, sizeof(SSAAOffsets) },
          { 4, internals.Sampler } },
        "SSAABindGroup2"));
  }

  if (!internals.Pipeline1 || !internals.Pipeline2)
  {
    const std::string source = rw->PreprocessShaderSource(vtkSSAAPassFSWGSL);
    WGPUBindGroupLayout bindGroupLayout = internals.Layout;
    WGPUPipelineLayout layout =
      vtkWebGPUPipelineLayoutInternals::MakeBasicPipelineLayout(device, &bindGroupLayout);
    wgpuPipelineLayoutSetLabel(layout, WGPUStringView{ "SSAA pipeline layout", WGPU_STRLEN });

    std::vector<WGPUColorTargetState> targets{ WGPU_COLOR_TARGET_STATE_INIT,
      WGPU_COLOR_TARGET_STATE_INIT };
    targets[0].format = colorFormat;
    targets[1].format = rw->GetPreferredSelectorIdsTextureFormat();
    vtkWebGPU::ShaderModule module = vtkWebGPU::ShaderModule::Acquire(
      vtkWebGPUShaderModuleInternals::CreateFromWGSL(device, source));
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.targetCount = 2;
    fragment.targets = targets.data();
    fragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
    fragment.module = module;

    WGPUDepthStencilState depthStencilState = WGPU_DEPTH_STENCIL_STATE_INIT;
    depthStencilState.format = WGPUTextureFormat_Depth24Plus;
    depthStencilState.depthWriteEnabled = WGPUOptionalBool_True;
    depthStencilState.depthCompare = WGPUCompareFunction_Always;
    depthStencilState.depthBias = 0;
    depthStencilState.depthBiasSlopeScale = 0.0;
    depthStencilState.depthBiasClamp = 0.0;

    WGPURenderPipelineDescriptor RPDescriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    RPDescriptor.label = WGPUStringView{ "SSAAPipeline1", WGPU_STRLEN };
    RPDescriptor.layout = layout;
    RPDescriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
    RPDescriptor.vertex.bufferCount = 0;
    RPDescriptor.vertex.module = module;
    RPDescriptor.fragment = &fragment;
    RPDescriptor.depthStencil = &depthStencilState;
    RPDescriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;

    internals.Pipeline1 =
      vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &RPDescriptor));

    RPDescriptor.label = WGPUStringView{ "SSAAPipeline2", WGPU_STRLEN };
    depthStencilState.format = rw->GetDepthStencilFormat();
    internals.Pipeline2 =
      vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &RPDescriptor));
  }

  // First render at modified resolution through delegate
  if (ren->GetRenderStage() == vtkWebGPURenderer::RenderStageEnum::RecordingCommands)
  {
    bool previousUseBundles = ren->GetUseRenderBundles();
    ren->SetUseRenderBundles(false);
    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor(
      { internals.FullColorTextureView, internals.FullIDTextureView },
      internals.FullDepthTextureView,
      /*clearColor=*/false, /*clearDepth=*/false, /*clearStencil=*/false);
    renderPassDescriptor.DepthStencilAttachmentInfo.stencilLoadOp = WGPULoadOp_Undefined;
    renderPassDescriptor.DepthStencilAttachmentInfo.stencilStoreOp = WGPUStoreOp_Undefined;
    renderPassDescriptor.DepthStencilAttachmentInfo.stencilReadOnly = WGPUOptionalBool_True;
    renderPassDescriptor.label = WGPUStringView{ "vtkWebGPUSSAAPass::DelegateRender", WGPU_STRLEN };

    rpassEncoder = rw->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
    ren->SetRenderPassEncoder(rpassEncoder);
    wgpuRenderPassEncoderSetBindGroup(rpassEncoder, 0, ren->GetSceneBindGroup(), 0, nullptr);

    wgpuRenderPassEncoderSetViewport(rpassEncoder, 0, 0, static_cast<float>(modifiedWidth),
      static_cast<float>(modifiedHeight), 0.0, 1.0);
    wgpuRenderPassEncoderSetScissorRect(rpassEncoder, 0, 0, static_cast<uint32_t>(modifiedWidth),
      static_cast<uint32_t>(modifiedHeight));

    this->DelegatePass->Render(s);

    wgpuRenderPassEncoderEnd(rpassEncoder);
    vtkWebGPU::ReleaseAndNull(rpassEncoder, wgpuRenderPassEncoderRelease);

    // Composite the translucent fragments at the supersampled size, before the image is
    // downsampled.
    ren->ResolveDeepFramebuffer(internals.FullColorTextureView, internals.FullIDTextureView,
      internals.FullDepthTexture, 0, 0, modifiedWidth, modifiedHeight);

    this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();

    // First pass, downsampling to original width

    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor2(
      { internals.HalfColorTextureView, internals.HalfIDTextureView },
      internals.HalfDepthTextureView,
      /*clearColor=*/false, /*clearDepth=*/false, /*clearStencil=*/false);
    renderPassDescriptor2.label = WGPUStringView{ "vtkWebGPUSSAAPass::Render1", WGPU_STRLEN };
    renderPassDescriptor2.DepthStencilAttachmentInfo.stencilLoadOp = WGPULoadOp_Undefined;
    renderPassDescriptor2.DepthStencilAttachmentInfo.stencilStoreOp = WGPUStoreOp_Undefined;
    rpassEncoder = rw->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor2));
    ren->SetRenderPassEncoder(rpassEncoder);

    wgpuRenderPassEncoderSetPipeline(rpassEncoder, internals.Pipeline1);
    wgpuRenderPassEncoderSetBindGroup(rpassEncoder, 0, internals.BindGroup1, 0, nullptr);
    wgpuRenderPassEncoderSetViewport(
      rpassEncoder, 0, 0, static_cast<float>(width), static_cast<float>(modifiedHeight), 0.0, 1.0);
    wgpuRenderPassEncoderSetScissorRect(
      rpassEncoder, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(modifiedHeight));

    wgpuRenderPassEncoderDraw(rpassEncoder, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rpassEncoder);
    vtkWebGPU::ReleaseAndNull(rpassEncoder, wgpuRenderPassEncoderRelease);

    // Second pass, rendering at original resolution

    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor3(
      { ren->GetColorTextureView(), rw->GetHardwareSelectorAttachmentView() },
      rw->GetDepthStencilView(),
      /*clearColor=*/false, /*clearDepth=*/false, /*clearStencil=*/false);
    renderPassDescriptor3.label = WGPUStringView{ "vtkWebGPUSSAAPass::Render2", WGPU_STRLEN };
    rpassEncoder = rw->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor3));

    wgpuRenderPassEncoderSetPipeline(rpassEncoder, internals.Pipeline2);
    wgpuRenderPassEncoderSetBindGroup(rpassEncoder, 0, internals.BindGroup2, 0, nullptr);

    wgpuRenderPassEncoderSetViewport(rpassEncoder, originX, originY, static_cast<float>(width),
      static_cast<float>(height), 0.0, 1.0);
    wgpuRenderPassEncoderSetScissorRect(
      rpassEncoder, originX, originY, static_cast<uint32_t>(width), static_cast<uint32_t>(height));

    wgpuRenderPassEncoderDraw(rpassEncoder, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rpassEncoder);
    vtkWebGPU::ReleaseAndNull(rpassEncoder, wgpuRenderPassEncoderRelease);
    ren->SetRenderPassEncoder(nullptr);

    ren->SetUseRenderBundles(previousUseBundles);
  }
}

//------------------------------------------------------------------------------
// Description:
// Release graphics resources and ask components to release their own
// resources.
// \pre w_exists: w!=0
void vtkWebGPUSSAAPass::ReleaseGraphicsResources(vtkWindow* w)
{
  this->Superclass::ReleaseGraphicsResources(w);

  *this->Internals = vtkInternals();
}
VTK_ABI_NAMESPACE_END
