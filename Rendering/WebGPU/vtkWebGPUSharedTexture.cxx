// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUSharedTexture.h"

#include "Private/vtkWebGPUImplExtensions.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "vtkObjectFactory.h"
#include "vtkWeakPointer.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderPipelineCache.h"
#include "vtkWebGPURenderWindow.h"

// IOSurfaces are imported through Dawn's shared texture memory, resolved from the loaded library.
#if VTK_USE_DAWN_WEBGPU && defined(__APPLE__) && !defined(__EMSCRIPTEN__)
#define VTK_WEBGPU_IMPORT_IOSURFACE 1
#include "Private/vtkWebGPUProcLoader.h"
#include "vtkWebGPUProcTable.h"
#else
#define VTK_WEBGPU_IMPORT_IOSURFACE 0
#endif

#include <cstdint>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
#if VTK_WEBGPU_IMPORT_IOSURFACE
struct SharedTextureMemoryProcs
{
  VTKWGPUProcDeviceImportSharedTextureMemory DeviceImportSharedTextureMemory = nullptr;
  VTKWGPUProcSharedTextureMemoryCreateTexture CreateTexture = nullptr;
  VTKWGPUProcSharedTextureMemoryBeginAccess BeginAccess = nullptr;
  VTKWGPUProcSharedTextureMemoryEndAccess EndAccess = nullptr;
  VTKWGPUProcSharedTextureMemoryEndAccessStateFreeMembers EndAccessStateFreeMembers = nullptr;
  VTKWGPUProcSharedTextureMemoryRelease Release = nullptr;

  bool IsComplete() const
  {
    return this->DeviceImportSharedTextureMemory && this->CreateTexture && this->BeginAccess &&
      this->EndAccess && this->EndAccessStateFreeMembers && this->Release;
  }
};

template <typename TProc>
TProc ResolveProc(const char* name)
{
  return reinterpret_cast<TProc>(
    vtkWebGPUProcTableGetProc(vtkWebGPUProcTableGet(), WGPUStringView{ name, WGPU_STRLEN }));
}

// The entry points, or nullptr when the loaded implementation is not Dawn.
const SharedTextureMemoryProcs* GetSharedTextureMemoryProcs()
{
  vtkWebGPUProcLoader* loader = vtkWebGPUProcLoader::GetInstance();
  if (loader == nullptr || loader->GetImplementation() != vtkWebGPUProcLoader::Dawn)
  {
    return nullptr;
  }
  static const SharedTextureMemoryProcs procs = []()
  {
    SharedTextureMemoryProcs resolved;
    resolved.DeviceImportSharedTextureMemory =
      ResolveProc<VTKWGPUProcDeviceImportSharedTextureMemory>(
        "wgpuDeviceImportSharedTextureMemory");
    resolved.CreateTexture = ResolveProc<VTKWGPUProcSharedTextureMemoryCreateTexture>(
      "wgpuSharedTextureMemoryCreateTexture");
    resolved.BeginAccess =
      ResolveProc<VTKWGPUProcSharedTextureMemoryBeginAccess>("wgpuSharedTextureMemoryBeginAccess");
    resolved.EndAccess =
      ResolveProc<VTKWGPUProcSharedTextureMemoryEndAccess>("wgpuSharedTextureMemoryEndAccess");
    resolved.EndAccessStateFreeMembers =
      ResolveProc<VTKWGPUProcSharedTextureMemoryEndAccessStateFreeMembers>(
        "wgpuSharedTextureMemoryEndAccessStateFreeMembers");
    resolved.Release =
      ResolveProc<VTKWGPUProcSharedTextureMemoryRelease>("wgpuSharedTextureMemoryRelease");
    return resolved;
  }();
  return procs.IsComplete() ? &procs : nullptr;
}

// Encode a pass that sets the alpha of every pixel of `texture` to 1, keeping its color.
bool EncodeOpaqueAlpha(
  vtkWebGPURenderWindow* renderWindow, WGPUTexture texture, WGPUCommandEncoder encoder)
{
  const char* shaderSource = R"(
    @vertex
    fn vertexMain(@builtin(vertex_index) vertexId: u32) -> @builtin(position) vec4<f32> {
      // One triangle that covers the whole texture.
      let xy = vec2<f32>(f32((vertexId << 1u) & 2u), f32(vertexId & 2u));
      return vec4<f32>(xy * 2.0 - 1.0, 0.0, 1.0);
    }

    @fragment
    fn fragmentMain() -> @location(0) vec4<f32> {
      return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
  )";
  vtkWebGPURenderPipelineDescriptorInternals pipelineDescriptor;
  pipelineDescriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture opaque alpha", WGPU_STRLEN };
  pipelineDescriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  pipelineDescriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  pipelineDescriptor.cTargets[0].format = wgpuTextureGetFormat(texture);
  pipelineDescriptor.cTargets[0].writeMask = WGPUColorWriteMask_Alpha;
  pipelineDescriptor.DisableDepthStencil();

  vtkWebGPURenderPipelineCache* cache = renderWindow->GetWGPUPipelineCache();
  const std::string key = cache->GetPipelineKey(&pipelineDescriptor, shaderSource);
  WGPURenderPipeline pipeline = cache->GetRenderPipeline(key);
  if (pipeline == nullptr)
  {
    cache->CreateRenderPipeline(&pipelineDescriptor, renderWindow, shaderSource);
    pipeline = cache->GetRenderPipeline(key);
  }
  if (pipeline == nullptr)
  {
    return false;
  }

  WGPUTextureView view = wgpuTextureCreateView(texture, nullptr);
  WGPURenderPassColorAttachment colorAttachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  colorAttachment.view = view;
  colorAttachment.loadOp = WGPULoadOp_Load;
  colorAttachment.storeOp = WGPUStoreOp_Store;
  WGPURenderPassDescriptor passDescriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  passDescriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture opaque alpha", WGPU_STRLEN };
  passDescriptor.colorAttachmentCount = 1;
  passDescriptor.colorAttachments = &colorAttachment;
  WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDescriptor);
  wgpuRenderPassEncoderSetPipeline(pass, pipeline);
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
  wgpuRenderPassEncoderRelease(pass);
  wgpuTextureViewRelease(view);
  return true;
}
#endif
}

//------------------------------------------------------------------------------
struct vtkWebGPUSharedTexture::vtkInternals
{
  vtkWeakPointer<vtkWebGPURenderWindow> RenderWindow;
  // The device the memory was imported on; it is useless on any other.
  WGPUDevice Device = nullptr;
#if VTK_WEBGPU_IMPORT_IOSURFACE
  VTKWGPUSharedTextureMemory Memory = nullptr;
#endif
  WGPUTexture Texture = nullptr;
  std::uint32_t Width = 0;
  std::uint32_t Height = 0;
  // Whether the memory holds an image Dawn wrote, as reported by the last access.
  bool ContentsInitialized = false;
};

vtkStandardNewMacro(vtkWebGPUSharedTexture);

//------------------------------------------------------------------------------
vtkWebGPUSharedTexture::vtkWebGPUSharedTexture()
  : Internals(new vtkInternals())
{
}

//------------------------------------------------------------------------------
vtkWebGPUSharedTexture::~vtkWebGPUSharedTexture()
{
  this->ReleaseResources();
}

//------------------------------------------------------------------------------
void vtkWebGPUSharedTexture::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Width: " << this->GetWidth() << '\n';
  os << indent << "Height: " << this->GetHeight() << '\n';
  os << indent << "Opaque: " << this->Opaque << '\n';
}

//------------------------------------------------------------------------------
void vtkWebGPUSharedTexture::RequestFeatures(vtkWebGPUConfiguration* configuration)
{
#if VTK_WEBGPU_IMPORT_IOSURFACE
  if (configuration != nullptr)
  {
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedTextureMemoryIOSurface);
    // Dawn hands out a shared event fence at the end of every access to an IOSurface.
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedFenceMTLSharedEvent);
  }
#else
  (void)configuration;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsIOSurfaceSupported(vtkWebGPURenderWindow* renderWindow)
{
#if VTK_WEBGPU_IMPORT_IOSURFACE
  if (renderWindow == nullptr || GetSharedTextureMemoryProcs() == nullptr)
  {
    return false;
  }
  vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
  return configuration != nullptr &&
    configuration->HasFeature(VTK_WGPUFeatureName_SharedTextureMemoryIOSurface) &&
    configuration->HasFeature(VTK_WGPUFeatureName_SharedFenceMTLSharedEvent);
#else
  (void)renderWindow;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::ImportIOSurface(vtkWebGPURenderWindow* renderWindow, void* ioSurface)
{
  this->ReleaseResources();
#if VTK_WEBGPU_IMPORT_IOSURFACE
  if (ioSurface == nullptr || !vtkWebGPUSharedTexture::IsIOSurfaceSupported(renderWindow))
  {
    vtkErrorMacro(<< "Cannot import an IOSurface: the render window's device does not support it.");
    return false;
  }
  const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs();
  auto& internals = *this->Internals;

  VTKWGPUSharedTextureMemoryIOSurfaceDescriptor ioSurfaceDescriptor = {};
  ioSurfaceDescriptor.chain.sType = VTK_WGPUSType_SharedTextureMemoryIOSurfaceDescriptor;
  ioSurfaceDescriptor.ioSurface = ioSurface;
  ioSurfaceDescriptor.allowStorageBinding = false;
  VTKWGPUSharedTextureMemoryDescriptor descriptor = {};
  descriptor.nextInChain = &ioSurfaceDescriptor.chain;
  descriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture", WGPU_STRLEN };

  WGPUDevice device = renderWindow->GetDevice();
  internals.Memory = procs->DeviceImportSharedTextureMemory(device, &descriptor);
  if (internals.Memory == nullptr)
  {
    vtkErrorMacro(<< "Failed to import the IOSurface.");
    return false;
  }
  // The texture takes the memory's size, format and every usage it supports.
  internals.Texture = procs->CreateTexture(internals.Memory, nullptr);
  if (internals.Texture == nullptr)
  {
    vtkErrorMacro(<< "Failed to create a texture from the imported IOSurface.");
    this->ReleaseResources();
    return false;
  }
  if (wgpuTextureGetFormat(internals.Texture) != renderWindow->GetOffscreenColorTextureFormat())
  {
    vtkErrorMacro(<< "The IOSurface's pixel format does not match the render window's color "
                     "attachment.");
    this->ReleaseResources();
    return false;
  }
  internals.RenderWindow = renderWindow;
  internals.Device = device;
  internals.Width = wgpuTextureGetWidth(internals.Texture);
  internals.Height = wgpuTextureGetHeight(internals.Texture);
  internals.ContentsInitialized = false;
  return true;
#else
  (void)renderWindow;
  (void)ioSurface;
  vtkErrorMacro(<< "Importing an IOSurface needs VTK built with VTK_USE_DAWN_WEBGPU on macOS.");
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::CopyFromRenderWindow()
{
#if VTK_WEBGPU_IMPORT_IOSURFACE
  auto& internals = *this->Internals;
  vtkWebGPURenderWindow* renderWindow = internals.RenderWindow;
  if (renderWindow == nullptr || internals.Texture == nullptr ||
    renderWindow->GetDevice() != internals.Device)
  {
    return false;
  }
  WGPUTexture source = renderWindow->GetOffscreenColorAttachmentTexture();
  if (source == nullptr || wgpuTextureGetWidth(source) != internals.Width ||
    wgpuTextureGetHeight(source) != internals.Height)
  {
    return false;
  }
  if (this->Opaque &&
    (wgpuTextureGetUsage(internals.Texture) & WGPUTextureUsage_RenderAttachment) == 0)
  {
    vtkErrorMacro(<< "Cannot make the shared memory opaque: it does not allow rendering into it.");
    return false;
  }
  const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs();

  // The other API reads the memory only between calls of this method, after the wait below, so
  // there is no fence to wait for before writing.
  VTKWGPUSharedTextureMemoryBeginAccessDescriptor beginAccess = {};
  beginAccess.concurrentRead = false;
  beginAccess.initialized = internals.ContentsInitialized;
  if (procs->BeginAccess(internals.Memory, internals.Texture, &beginAccess) != WGPUStatus_Success)
  {
    vtkErrorMacro(<< "Failed to begin access to the shared memory.");
    return false;
  }

  WGPUCommandEncoderDescriptor encoderDescriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  encoderDescriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture copy", WGPU_STRLEN };
  WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(internals.Device, &encoderDescriptor);
  WGPUTexelCopyTextureInfo copySource = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  copySource.texture = source;
  WGPUTexelCopyTextureInfo copyDestination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  copyDestination.texture = internals.Texture;
  const WGPUExtent3D extent = { internals.Width, internals.Height, 1 };
  wgpuCommandEncoderCopyTextureToTexture(encoder, &copySource, &copyDestination, &extent);
  const bool madeOpaque =
    !this->Opaque || EncodeOpaqueAlpha(renderWindow, internals.Texture, encoder);
  WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
  renderWindow->FlushCommandBuffers(1, &commands);
  wgpuCommandBufferRelease(commands);
  wgpuCommandEncoderRelease(encoder);

  VTKWGPUSharedTextureMemoryEndAccessState endAccess = {};
  const bool ended =
    procs->EndAccess(internals.Memory, internals.Texture, &endAccess) == WGPUStatus_Success;
  internals.ContentsInitialized = ended && endAccess.initialized;
  // The fences signal when the copy completes. Waiting for the queue below covers them.
  procs->EndAccessStateFreeMembers(endAccess);
  if (!ended)
  {
    vtkErrorMacro(<< "Failed to end access to the shared memory.");
    return false;
  }

  renderWindow->WaitForCompletion();
  if (!madeOpaque)
  {
    vtkErrorMacro(<< "Failed to make the shared memory opaque.");
  }
  return madeOpaque;
#else
  return false;
#endif
}

//------------------------------------------------------------------------------
void vtkWebGPUSharedTexture::ReleaseResources()
{
  auto& internals = *this->Internals;
  if (internals.Texture != nullptr)
  {
    wgpuTextureRelease(internals.Texture);
    internals.Texture = nullptr;
  }
#if VTK_WEBGPU_IMPORT_IOSURFACE
  if (internals.Memory != nullptr)
  {
    if (const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs())
    {
      procs->Release(internals.Memory);
    }
    internals.Memory = nullptr;
  }
#endif
  internals.RenderWindow = nullptr;
  internals.Device = nullptr;
  internals.Width = 0;
  internals.Height = 0;
  internals.ContentsInitialized = false;
}

//------------------------------------------------------------------------------
int vtkWebGPUSharedTexture::GetWidth() const
{
  return static_cast<int>(this->Internals->Width);
}

//------------------------------------------------------------------------------
int vtkWebGPUSharedTexture::GetHeight() const
{
  return static_cast<int>(this->Internals->Height);
}

VTK_ABI_NAMESPACE_END
