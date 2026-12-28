// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUExternalVolumeMapper.h"

#include "vtkCommand.h"
#include "vtkCompositeDataSet.h"
#include "vtkDataArray.h"
#include "vtkDataObjectSummary.h"
#include "vtkExternalDataObject.h"
#include "vtkFloatArray.h"
#include "vtkInformation.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// A triangle over the viewport; the picture's first row is the bottom one.
const char* BlendSource = R"(
struct VertexOutput
{
  @builtin(position) position: vec4<f32>,
  @location(0) uv: vec2<f32>,
};

@vertex
fn vertexMain(@builtin(vertex_index) index: u32) -> VertexOutput
{
  let corner = vec2<f32>(f32((index << 1u) & 2u), f32(index & 2u));
  var out: VertexOutput;
  out.position = vec4<f32>(corner * 2.0 - 1.0, 0.0, 1.0);
  out.uv = corner;
  return out;
}

@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var imageSampler: sampler;

@fragment
fn fragmentMain(in: VertexOutput) -> @location(0) vec4<f32>
{
  return textureSampleLevel(image, imageSampler, in.uv, 0.0);
}
)";

WGPUStringView View(const char* text)
{
  return WGPUStringView{ text, WGPU_STRLEN };
}
}

//------------------------------------------------------------------------------
class vtkWebGPUExternalVolumeMapper::vtkInternals
{
public:
  // What one renderer draws with. Each renderer has its own: renderers that share the mapper
  // (side by side, or in other windows) upload their pictures before the frame's draws run, and
  // a window's resources belong to its device.
  struct Slot
  {
    WGPUDevice Device = nullptr;
    WGPUTexture Texture = nullptr;
    WGPUTextureView View = nullptr;
    WGPUSampler Sampler = nullptr;
    WGPURenderPipeline Pipeline = nullptr;
    WGPUBindGroup BindGroup = nullptr;
    WGPUTextureFormat TextureFormat = WGPUTextureFormat_Undefined;
    WGPUTextureFormat TargetFormat = WGPUTextureFormat_Undefined;
    int TextureSize[2] = { 0, 0 };

    void Release()
    {
      if (this->BindGroup != nullptr)
      {
        wgpuBindGroupRelease(this->BindGroup);
        this->BindGroup = nullptr;
      }
      if (this->Pipeline != nullptr)
      {
        wgpuRenderPipelineRelease(this->Pipeline);
        this->Pipeline = nullptr;
      }
      if (this->Sampler != nullptr)
      {
        wgpuSamplerRelease(this->Sampler);
        this->Sampler = nullptr;
      }
      if (this->View != nullptr)
      {
        wgpuTextureViewRelease(this->View);
        this->View = nullptr;
      }
      if (this->Texture != nullptr)
      {
        wgpuTextureRelease(this->Texture);
        this->Texture = nullptr;
      }
      this->Device = nullptr;
      this->TextureFormat = WGPUTextureFormat_Undefined;
      this->TargetFormat = WGPUTextureFormat_Undefined;
      this->TextureSize[0] = this->TextureSize[1] = 0;
    }
  };

  std::map<vtkRenderer*, Slot> Slots;
  std::vector<unsigned char> Bytes;

  void Release()
  {
    for (auto& entry : this->Slots)
    {
      entry.second.Release();
    }
    this->Slots.clear();
  }
};

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUExternalVolumeMapper);

//------------------------------------------------------------------------------
vtkWebGPUExternalVolumeMapper::vtkWebGPUExternalVolumeMapper()
  : Internals(new vtkInternals)
{
  vtkMath::UninitializeBounds(this->CustomBounds);
}

//------------------------------------------------------------------------------
vtkWebGPUExternalVolumeMapper::~vtkWebGPUExternalVolumeMapper()
{
  this->Internals->Release();
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "NeedsDepth: " << (this->NeedsDepth ? "On" : "Off") << "\n";
}

//------------------------------------------------------------------------------
int vtkWebGPUExternalVolumeMapper::FillInputPortInformation(
  int vtkNotUsed(port), vtkInformation* info)
{
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkDataObject");
  return 1;
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::SetBounds(
  double xmin, double xmax, double ymin, double ymax, double zmin, double zmax)
{
  const double bounds[6] = { xmin, xmax, ymin, ymax, zmin, zmax };
  std::copy(bounds, bounds + 6, this->CustomBounds);
  this->HasCustomBounds = true;
  this->Modified();
}

//------------------------------------------------------------------------------
double* vtkWebGPUExternalVolumeMapper::GetBounds()
{
  // Kept in Bounds too, which GetBounds(double[6]), GetCenter() and GetLength() read.
  if (this->HasCustomBounds)
  {
    std::copy(this->CustomBounds, this->CustomBounds + 6, this->Bounds);
    return this->Bounds;
  }
  // vtkAbstractVolumeMapper takes the bounds of a dataset only.
  if (this->GetNumberOfInputConnections(0) > 0)
  {
    this->Update();
    if (auto* composite = vtkCompositeDataSet::SafeDownCast(this->GetInputDataObject(0, 0)))
    {
      composite->GetBounds(this->Bounds);
      return this->Bounds;
    }
  }
  if (auto* external = vtkExternalDataObject::SafeDownCast(this->GetInputDataObject(0, 0)))
  {
    vtkNew<vtkDataObjectSummary> summary;
    if (external->Describe(summary) && summary->HasBounds())
    {
      summary->GetBounds(this->Bounds);
      return this->Bounds;
    }
  }
  return this->Superclass::GetBounds();
}

//------------------------------------------------------------------------------
vtkFloatArray* vtkWebGPUExternalVolumeMapper::GetDepth()
{
  return this->Depth;
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::SetImage(vtkDataArray* rgba, int width, int height)
{
  this->Image = rgba;
  this->ImageSize[0] = width;
  this->ImageSize[1] = height;
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::ReleaseGraphicsResources(vtkWindow* window)
{
  this->Internals->Release();
  this->Superclass::ReleaseGraphicsResources(window);
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::RenderImage(
  vtkRenderer* vtkNotUsed(ren), vtkVolume* vtkNotUsed(vol))
{
  this->InvokeEvent(vtkCommand::RenderEvent);
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::Render(vtkRenderer* ren, vtkVolume* vol)
{
  auto* renderer = vtkWebGPURenderer::SafeDownCast(ren);
  if (renderer == nullptr || vtkWebGPURenderWindow::SafeDownCast(ren->GetRenderWindow()) == nullptr)
  {
    vtkErrorMacro(<< "A WebGPU render window and renderer are required.");
    return;
  }
  switch (renderer->GetRenderStage())
  {
    case vtkWebGPURenderer::RenderStageEnum::RecordingCommands:
      // The depth the opaque geometry leaves is still being written: draw once that pass has
      // been flushed.
      renderer->AddPostRasterizationProp(vol);
      break;
    case vtkWebGPURenderer::RenderStageEnum::RenderPostRasterization:
      this->Composite(ren, vol);
      break;
    default:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUExternalVolumeMapper::Composite(vtkRenderer* ren, vtkVolume* vol)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(ren->GetRenderWindow());
  auto& internals = *this->Internals;
  int width = 0, height = 0, x = 0, y = 0;
  ren->GetTiledSizeAndOrigin(&width, &height, &x, &y);
  if (width <= 0 || height <= 0)
  {
    return;
  }

  // 1. The depth the opaque geometry left.
  this->DepthSize[0] = this->DepthSize[1] = 0;
  this->Depth->SetNumberOfTuples(0);
  if (this->NeedsDepth)
  {
    this->Depth->SetNumberOfComponents(1);
    this->Depth->SetNumberOfTuples(static_cast<vtkIdType>(width) * height);
    window->GetZbufferData(x, y, x + width - 1, y + height - 1, this->Depth->GetPointer(0));
    this->DepthSize[0] = width;
    this->DepthSize[1] = height;
  }

  // 2. The picture.
  this->Image = nullptr;
  this->CurrentRenderer = ren;
  this->CurrentVolume = vol;
  this->RenderImage(ren, vol);
  this->CurrentRenderer = nullptr;
  this->CurrentVolume = nullptr;
  vtkSmartPointer<vtkDataArray> image = this->Image;
  this->Image = nullptr;
  const int imageWidth = this->ImageSize[0];
  const int imageHeight = this->ImageSize[1];
  if (image == nullptr)
  {
    return; // nothing to draw this frame
  }
  if (imageWidth <= 0 || imageHeight <= 0 || image->GetNumberOfComponents() != 4 ||
    image->GetNumberOfTuples() != static_cast<vtkIdType>(imageWidth) * imageHeight)
  {
    vtkErrorMacro(<< "SetImage needs width * height tuples of 4 components.");
    return;
  }

  // 3. The picture as a texture, this renderer's.
  auto* configuration = window->GetWGPUConfiguration();
  WGPUDevice device = window->GetDevice();
  auto& slot = internals.Slots[ren];
  if (slot.Device != device)
  {
    slot.Release();
    slot.Device = device;
  }
  auto* floats = vtkFloatArray::SafeDownCast(image);
  auto* bytes = vtkUnsignedCharArray::SafeDownCast(image);
  if (floats == nullptr && bytes == nullptr)
  {
    vtkErrorMacro(<< "SetImage takes a vtkFloatArray or a vtkUnsignedCharArray.");
    return;
  }
  const void* data = nullptr;
  WGPUTextureFormat format = WGPUTextureFormat_RGBA8Unorm;
  std::uint32_t pixelBytes = 4;
  const std::size_t values = static_cast<std::size_t>(imageWidth) * imageHeight * 4;
  if (floats != nullptr && configuration->HasFeature(WGPUFeatureName_Float32Filterable))
  {
    data = floats->GetPointer(0);
    format = WGPUTextureFormat_RGBA32Float;
    pixelBytes = 16;
  }
  else if (floats != nullptr)
  {
    // A device that cannot filter 32-bit floats draws the picture in 8 bits.
    internals.Bytes.resize(values);
    const float* source = floats->GetPointer(0);
    for (std::size_t i = 0; i < values; ++i)
    {
      internals.Bytes[i] =
        static_cast<unsigned char>(std::min(std::max(source[i], 0.0f), 1.0f) * 255.0f + 0.5f);
    }
    data = internals.Bytes.data();
  }
  else
  {
    data = bytes->GetPointer(0);
  }
  if (slot.Texture == nullptr || slot.TextureFormat != format ||
    slot.TextureSize[0] != imageWidth || slot.TextureSize[1] != imageHeight)
  {
    if (slot.BindGroup != nullptr)
    {
      wgpuBindGroupRelease(slot.BindGroup);
      slot.BindGroup = nullptr;
    }
    if (slot.View != nullptr)
    {
      wgpuTextureViewRelease(slot.View);
    }
    if (slot.Texture != nullptr)
    {
      wgpuTextureRelease(slot.Texture);
    }
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = View("ExternalVolumeImage");
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.format = format;
    descriptor.size = { static_cast<std::uint32_t>(imageWidth),
      static_cast<std::uint32_t>(imageHeight), 1 };
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    slot.Texture = configuration->CreateTexture(descriptor);
    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.format = format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2D;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.arrayLayerCount = 1;
    slot.View = configuration->CreateView(slot.Texture, viewDescriptor);
    slot.TextureFormat = format;
    slot.TextureSize[0] = imageWidth;
    slot.TextureSize[1] = imageHeight;
  }
  configuration->WriteTexture(
    slot.Texture, pixelBytes * imageWidth, pixelBytes * imageWidth * imageHeight, data);

  if (slot.Sampler == nullptr)
  {
    WGPUSamplerDescriptor descriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    descriptor.label = View("ExternalVolumeImageSampler");
    descriptor.magFilter = WGPUFilterMode_Linear;
    descriptor.minFilter = WGPUFilterMode_Linear;
    descriptor.addressModeU = WGPUAddressMode_ClampToEdge;
    descriptor.addressModeV = WGPUAddressMode_ClampToEdge;
    slot.Sampler = wgpuDeviceCreateSampler(device, &descriptor);
  }

  // 4. The pipeline: source over, the colour premultiplied.
  const WGPUTextureFormat targetFormat = window->GetOffscreenColorTextureFormat();
  if (slot.Pipeline == nullptr || slot.TargetFormat != targetFormat)
  {
    if (slot.Pipeline != nullptr)
    {
      wgpuRenderPipelineRelease(slot.Pipeline);
    }
    if (slot.BindGroup != nullptr)
    {
      wgpuBindGroupRelease(slot.BindGroup);
      slot.BindGroup = nullptr;
    }
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = View(BlendSource);
    WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    moduleDescriptor.label = View("ExternalVolumeBlend");
    moduleDescriptor.nextInChain = &wgsl.chain;
    WGPUShaderModule shaderModule = wgpuDeviceCreateShaderModule(device, &moduleDescriptor);

    WGPUBlendComponent blend = WGPU_BLEND_COMPONENT_INIT;
    blend.srcFactor = WGPUBlendFactor_One;
    blend.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend.operation = WGPUBlendOperation_Add;
    WGPUBlendState blendState = WGPU_BLEND_STATE_INIT;
    blendState.color = blend;
    blendState.alpha = blend;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = targetFormat;
    target.blend = &blendState;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = shaderModule;
    fragment.entryPoint = View("fragmentMain");
    fragment.targetCount = 1;
    fragment.targets = &target;

    WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    descriptor.label = View("ExternalVolumeBlendPipeline");
    descriptor.layout = nullptr; // from the shader
    descriptor.vertex.module = shaderModule;
    descriptor.vertex.entryPoint = View("vertexMain");
    descriptor.vertex.bufferCount = 0;
    descriptor.fragment = &fragment;
    descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    descriptor.primitive.cullMode = WGPUCullMode_None;
    descriptor.multisample.count = 1;
    descriptor.multisample.mask = 0xFFFFFFFF;
    slot.Pipeline = wgpuDeviceCreateRenderPipeline(device, &descriptor);
    wgpuShaderModuleRelease(shaderModule);
    slot.TargetFormat = targetFormat;
  }
  if (slot.Pipeline == nullptr)
  {
    return;
  }
  if (slot.BindGroup == nullptr)
  {
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(slot.Pipeline, 0);
    WGPUBindGroupEntry entries[2];
    entries[0] = WGPU_BIND_GROUP_ENTRY_INIT;
    entries[0].binding = 0;
    entries[0].textureView = slot.View;
    entries[1] = WGPU_BIND_GROUP_ENTRY_INIT;
    entries[1].binding = 1;
    entries[1].sampler = slot.Sampler;
    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.label = View("ExternalVolumeBlendBindGroup");
    descriptor.layout = layout;
    descriptor.entryCount = 2;
    descriptor.entries = entries;
    slot.BindGroup = wgpuDeviceCreateBindGroup(device, &descriptor);
    wgpuBindGroupLayoutRelease(layout);
  }

  // 5. Over the frame, in the renderer's viewport (whose origin is its lower left corner; the
  // attachment's is the upper left).
  WGPURenderPassColorAttachment attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  attachment.view = window->GetOffscreenColorAttachmentView();
  attachment.loadOp = WGPULoadOp_Load;
  attachment.storeOp = WGPUStoreOp_Store;
  WGPURenderPassDescriptor passDescriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  passDescriptor.label = View("ExternalVolumeBlendPass");
  passDescriptor.colorAttachmentCount = 1;
  passDescriptor.colorAttachments = &attachment;
  WGPURenderPassEncoder pass = window->NewRenderPass(passDescriptor);
  if (pass == nullptr)
  {
    return;
  }
  // The window's size without the tile scale, which the viewport is in.
  const int* windowSize = window->GetActualSize();
  const float top = static_cast<float>(windowSize[1] - (y + height));
  wgpuRenderPassEncoderSetViewport(pass, static_cast<float>(x), top, static_cast<float>(width),
    static_cast<float>(height), 0.0f, 1.0f);
  wgpuRenderPassEncoderSetScissorRect(pass, static_cast<std::uint32_t>(x),
    static_cast<std::uint32_t>(std::max(top, 0.0f)), static_cast<std::uint32_t>(width),
    static_cast<std::uint32_t>(height));
  wgpuRenderPassEncoderSetPipeline(pass, slot.Pipeline);
  wgpuRenderPassEncoderSetBindGroup(pass, 0, slot.BindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
  wgpuRenderPassEncoderRelease(pass);
}

VTK_ABI_NAMESPACE_END
