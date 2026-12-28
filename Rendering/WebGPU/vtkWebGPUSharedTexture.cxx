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

// Memory is imported through Dawn's shared texture memory, resolved from the loaded library. Each
// kind of memory works only where Dawn reports its feature, so none needs a platform check here.
#if VTK_USE_DAWN_WEBGPU && !defined(__EMSCRIPTEN__)
#define VTK_WEBGPU_SHARED_TEXTURE_MEMORY 1
#include "Private/vtkWebGPUProcLoader.h"
#include "vtkWebGPUProcTable.h"
#else
#define VTK_WEBGPU_SHARED_TEXTURE_MEMORY 0
#endif

#ifndef _WIN32
#include <unistd.h> // for dup, close
#endif

#include <cstdint>
#include <initializer_list>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
void CloseFD(int& fd)
{
#ifndef _WIN32
  if (fd >= 0)
  {
    ::close(fd);
  }
#endif
  fd = -1;
}

#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
struct SharedTextureMemoryProcs
{
  VTKWGPUProcDeviceImportSharedTextureMemory DeviceImportSharedTextureMemory = nullptr;
  VTKWGPUProcSharedTextureMemoryCreateTexture CreateTexture = nullptr;
  VTKWGPUProcSharedTextureMemoryBeginAccess BeginAccess = nullptr;
  VTKWGPUProcSharedTextureMemoryEndAccess EndAccess = nullptr;
  VTKWGPUProcSharedTextureMemoryEndAccessStateFreeMembers EndAccessStateFreeMembers = nullptr;
  VTKWGPUProcSharedTextureMemoryRelease Release = nullptr;
  VTKWGPUProcSharedFenceExportInfo FenceExportInfo = nullptr;

  bool IsComplete() const
  {
    return this->DeviceImportSharedTextureMemory && this->CreateTexture && this->BeginAccess &&
      this->EndAccess && this->EndAccessStateFreeMembers && this->Release && this->FenceExportInfo;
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
    resolved.FenceExportInfo =
      ResolveProc<VTKWGPUProcSharedFenceExportInfo>("wgpuSharedFenceExportInfo");
    return resolved;
  }();
  return procs.IsComplete() ? &procs : nullptr;
}

// Whether the device of `renderWindow` can import with Dawn and has every feature in `features`.
bool HasFeatures(
  vtkWebGPURenderWindow* renderWindow, std::initializer_list<WGPUFeatureName> features)
{
  if (renderWindow == nullptr || GetSharedTextureMemoryProcs() == nullptr)
  {
    return false;
  }
  vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
  if (configuration == nullptr)
  {
    return false;
  }
  for (WGPUFeatureName feature : features)
  {
    if (!configuration->HasFeature(feature))
    {
      return false;
    }
  }
  return true;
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
  enum class MemoryKind
  {
    None,
    IOSurface,
    DXGISharedHandle,
    OpaqueFD
  };

  vtkWeakPointer<vtkWebGPURenderWindow> RenderWindow;
  // The device the memory was imported on; it is useless on any other.
  WGPUDevice Device = nullptr;
  MemoryKind Kind = MemoryKind::None;
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  VTKWGPUSharedTextureMemory Memory = nullptr;
#endif
  WGPUTexture Texture = nullptr;
  std::uint32_t Width = 0;
  std::uint32_t Height = 0;
  // Whether the memory holds an image Dawn wrote, as reported by the last access.
  bool ContentsInitialized = false;
  // Between BeginAccess() and EndAccess().
  bool Accessed = false;
  // For memory imported from a file descriptor: the semaphore the last access signaled, not taken
  // yet, and the layout Dawn handed the image over in.
  int VkSemaphoreFD = -1;
  int VkImageLayout = 0;

#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  // Import the memory that `chain` describes on the device of `renderWindow`. Returns an error
  // message, or nullptr on success.
  const char* Import(vtkWebGPURenderWindow* renderWindow, WGPUChainedStruct* chain, MemoryKind kind)
  {
    if (this->Memory != nullptr)
    {
      return "The memory imported before is still in use.";
    }
    const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs();
    VTKWGPUSharedTextureMemoryDescriptor descriptor = {};
    descriptor.nextInChain = chain;
    descriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture", WGPU_STRLEN };

    WGPUDevice device = renderWindow->GetDevice();
    this->Memory = procs->DeviceImportSharedTextureMemory(device, &descriptor);
    if (this->Memory == nullptr)
    {
      return "Failed to import the memory.";
    }
    // The texture takes the memory's size, format and every usage it supports. When the import
    // failed, Dawn returns an error object whose texture has no format.
    this->Texture = procs->CreateTexture(this->Memory, nullptr);
    if (this->Texture == nullptr)
    {
      return "Failed to create a texture from the imported memory.";
    }
    if (wgpuTextureGetFormat(this->Texture) != renderWindow->GetOffscreenColorTextureFormat())
    {
      return "The imported memory could not be used, or its pixel format does not match the "
             "render window's color attachment.";
    }
    this->RenderWindow = renderWindow;
    this->Device = device;
    this->Kind = kind;
    this->Width = wgpuTextureGetWidth(this->Texture);
    this->Height = wgpuTextureGetHeight(this->Texture);
    this->ContentsInitialized = false;
    return nullptr;
  }
#endif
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
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (configuration != nullptr)
  {
    // The configuration only asks the adapter for the features it has, so each platform gets the
    // ones of the memory it can import.
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedTextureMemoryIOSurface);
    // Dawn hands out a shared event fence at the end of every access to an IOSurface.
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedFenceMTLSharedEvent);
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedTextureMemoryDXGISharedHandle);
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedTextureMemoryOpaqueFD);
    // Dawn hands out a semaphore at the end of every access to Vulkan memory.
    configuration->RequestFeature(VTK_WGPUFeatureName_SharedFenceVkSemaphoreOpaqueFD);
  }
#else
  (void)configuration;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsIOSurfaceSupported(vtkWebGPURenderWindow* renderWindow)
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  return HasFeatures(renderWindow,
    { VTK_WGPUFeatureName_SharedTextureMemoryIOSurface,
      VTK_WGPUFeatureName_SharedFenceMTLSharedEvent });
#else
  (void)renderWindow;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsDXGISharedHandleSupported(vtkWebGPURenderWindow* renderWindow)
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  // Without the shared fence feature, Dawn ends each access without a fence, and the wait at the
  // end of CopyFromRenderWindow() is what tells that the copy is done.
  return HasFeatures(renderWindow, { VTK_WGPUFeatureName_SharedTextureMemoryDXGISharedHandle });
#else
  (void)renderWindow;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsOpaqueFDSupported(vtkWebGPURenderWindow* renderWindow)
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  return HasFeatures(renderWindow,
    { VTK_WGPUFeatureName_SharedTextureMemoryOpaqueFD,
      VTK_WGPUFeatureName_SharedFenceVkSemaphoreOpaqueFD });
#else
  (void)renderWindow;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::ImportIOSurface(vtkWebGPURenderWindow* renderWindow, void* ioSurface)
{
  this->ReleaseResources();
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (ioSurface == nullptr || !vtkWebGPUSharedTexture::IsIOSurfaceSupported(renderWindow))
  {
    vtkErrorMacro(<< "Cannot import an IOSurface: the render window's device does not support it.");
    return false;
  }
  VTKWGPUSharedTextureMemoryIOSurfaceDescriptor ioSurfaceDescriptor = {};
  ioSurfaceDescriptor.chain.sType = VTK_WGPUSType_SharedTextureMemoryIOSurfaceDescriptor;
  ioSurfaceDescriptor.ioSurface = ioSurface;
  // Compute pipelines write into the render window's color attachment.
  ioSurfaceDescriptor.allowStorageBinding = true;
  if (const char* error = this->Internals->Import(
        renderWindow, &ioSurfaceDescriptor.chain, vtkInternals::MemoryKind::IOSurface))
  {
    vtkErrorMacro(<< "IOSurface: " << error);
    this->ReleaseResources();
    return false;
  }
  return true;
#else
  (void)renderWindow;
  (void)ioSurface;
  vtkErrorMacro(<< "Importing an IOSurface needs VTK built with VTK_USE_DAWN_WEBGPU.");
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::ImportDXGISharedHandle(
  vtkWebGPURenderWindow* renderWindow, void* handle)
{
  this->ReleaseResources();
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (handle == nullptr || !vtkWebGPUSharedTexture::IsDXGISharedHandleSupported(renderWindow))
  {
    vtkErrorMacro(
      << "Cannot import a DXGI shared handle: the render window's device does not support it.");
    return false;
  }
  VTKWGPUSharedTextureMemoryDXGISharedHandleDescriptor handleDescriptor = {};
  handleDescriptor.chain.sType = VTK_WGPUSType_SharedTextureMemoryDXGISharedHandleDescriptor;
  handleDescriptor.handle = handle;
  handleDescriptor.useKeyedMutex = false;
  if (const char* error = this->Internals->Import(
        renderWindow, &handleDescriptor.chain, vtkInternals::MemoryKind::DXGISharedHandle))
  {
    vtkErrorMacro(<< "DXGI shared handle: " << error);
    this->ReleaseResources();
    return false;
  }
  return true;
#else
  (void)renderWindow;
  (void)handle;
  vtkErrorMacro(<< "Importing a DXGI shared handle needs VTK built with VTK_USE_DAWN_WEBGPU.");
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::ImportOpaqueFD(vtkWebGPURenderWindow* renderWindow,
  const void* vkImageCreateInfo, int memoryFD, unsigned int memoryTypeIndex,
  vtkTypeUInt64 allocationSize, bool dedicatedAllocation)
{
  this->ReleaseResources();
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (vkImageCreateInfo == nullptr || memoryFD < 0 ||
    !vtkWebGPUSharedTexture::IsOpaqueFDSupported(renderWindow))
  {
    vtkErrorMacro(<< "Cannot import Vulkan memory: the render window's device does not support "
                     "opaque file descriptors.");
    return false;
  }
  VTKWGPUSharedTextureMemoryOpaqueFDDescriptor fdDescriptor = {};
  fdDescriptor.chain.sType = VTK_WGPUSType_SharedTextureMemoryOpaqueFDDescriptor;
  fdDescriptor.vkImageCreateInfo = vkImageCreateInfo;
  fdDescriptor.memoryFD = memoryFD;
  fdDescriptor.memoryTypeIndex = memoryTypeIndex;
  fdDescriptor.allocationSize = allocationSize;
  fdDescriptor.dedicatedAllocation = dedicatedAllocation;
  if (const char* error = this->Internals->Import(
        renderWindow, &fdDescriptor.chain, vtkInternals::MemoryKind::OpaqueFD))
  {
    vtkErrorMacro(<< "Vulkan memory: " << error);
    this->ReleaseResources();
    return false;
  }
  return true;
#else
  (void)renderWindow;
  (void)vkImageCreateInfo;
  (void)memoryFD;
  (void)memoryTypeIndex;
  (void)allocationSize;
  (void)dedicatedAllocation;
  vtkErrorMacro(<< "Importing Vulkan memory needs VTK built with VTK_USE_DAWN_WEBGPU.");
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::BeginAccess(bool keepContents)
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  auto& internals = *this->Internals;
  const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs();
  if (procs == nullptr || internals.Memory == nullptr || internals.Texture == nullptr)
  {
    vtkErrorMacro(<< "No shared memory to access.");
    return false;
  }
  if (!keepContents)
  {
    // A semaphore of the previous image that nobody took is of no use any more.
    CloseFD(internals.VkSemaphoreFD);
    internals.VkImageLayout = 0;
  }

  // The other API is done with the memory by now, so there is no fence to wait for.
  VTKWGPUSharedTextureMemoryBeginAccessDescriptor beginAccess = {};
  beginAccess.concurrentRead = false;
  beginAccess.initialized = internals.ContentsInitialized;
  // Dawn is not told in which layout Vulkan memory comes back from the other API. Acquire it from
  // an undefined layout, which drops the contents, unless they are still needed.
  VTKWGPUSharedTextureMemoryVkImageLayoutBeginState layoutBegin = {};
  if (internals.Kind == vtkInternals::MemoryKind::OpaqueFD)
  {
    layoutBegin.chain.sType = VTK_WGPUSType_SharedTextureMemoryVkImageLayoutBeginState;
    layoutBegin.oldLayout = internals.VkImageLayout;
    layoutBegin.newLayout = internals.VkImageLayout;
    beginAccess.nextInChain = &layoutBegin.chain;
    beginAccess.initialized = internals.ContentsInitialized && internals.VkImageLayout != 0;
  }
  if (procs->BeginAccess(internals.Memory, internals.Texture, &beginAccess) != WGPUStatus_Success)
  {
    vtkErrorMacro(<< "Failed to begin access to the shared memory.");
    return false;
  }
  internals.Accessed = true;
  return true;
#else
  (void)keepContents;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::EndAccess()
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  auto& internals = *this->Internals;
  const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs();
  if (procs == nullptr || !internals.Accessed)
  {
    return false;
  }
  internals.Accessed = false;

  const bool vulkan = internals.Kind == vtkInternals::MemoryKind::OpaqueFD;
  VTKWGPUSharedTextureMemoryEndAccessState endAccess = {};
  VTKWGPUSharedTextureMemoryVkImageLayoutEndState layoutEnd = {};
  if (vulkan)
  {
    layoutEnd.chain.sType = VTK_WGPUSType_SharedTextureMemoryVkImageLayoutEndState;
    endAccess.nextInChain = &layoutEnd.chain;
  }
  const bool ended =
    procs->EndAccess(internals.Memory, internals.Texture, &endAccess) == WGPUStatus_Success;
  internals.ContentsInitialized = ended && endAccess.initialized;
  // The fences signal when the GPU is done, which callers wait for on the queue. Vulkan memory
  // changes hands with its semaphore, though: keep it for the other API. There is none when no
  // command used the memory.
  bool handedOver = true;
  if (ended && vulkan && endAccess.fenceCount > 0)
  {
    CloseFD(internals.VkSemaphoreFD);
    VTKWGPUSharedFenceVkSemaphoreOpaqueFDExportInfo fdInfo = {};
    fdInfo.chain.sType = VTK_WGPUSType_SharedFenceVkSemaphoreOpaqueFDExportInfo;
    fdInfo.handle = -1;
    VTKWGPUSharedFenceExportInfo exportInfo = {};
    exportInfo.nextInChain = &fdInfo.chain;
    procs->FenceExportInfo(endAccess.fences[0], &exportInfo);
#ifndef _WIN32
    if (exportInfo.type == VTK_WGPUSharedFenceType_VkSemaphoreOpaqueFD && fdInfo.handle >= 0)
    {
      // The fence owns its file descriptor, and goes away with the end access state.
      internals.VkSemaphoreFD = ::dup(fdInfo.handle);
      internals.VkImageLayout = layoutEnd.newLayout;
    }
#endif
    handedOver = internals.VkSemaphoreFD >= 0;
  }
  procs->EndAccessStateFreeMembers(endAccess);
  if (!ended)
  {
    vtkErrorMacro(<< "Failed to end access to the shared memory.");
  }
  else if (!handedOver)
  {
    vtkErrorMacro(<< "Dawn did not hand the Vulkan memory over with a semaphore.");
  }
  return ended && handedOver;
#else
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsAccessed() const
{
  return this->Internals->Accessed;
}

//------------------------------------------------------------------------------
WGPUTexture vtkWebGPUSharedTexture::GetTexture() const
{
  return this->Internals->Texture;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::IsImportedOnDeviceOf(vtkWebGPURenderWindow* renderWindow) const
{
  const auto& internals = *this->Internals;
  return internals.Texture != nullptr && internals.RenderWindow == renderWindow &&
    internals.Device == renderWindow->GetDevice();
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::EncodeOpaque(WGPUCommandEncoder encoder)
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (!this->Opaque)
  {
    return true;
  }
  if (encoder == nullptr ||
    !EncodeOpaqueAlpha(this->Internals->RenderWindow, this->Internals->Texture, encoder))
  {
    vtkErrorMacro(<< "Failed to make the shared memory opaque.");
    return false;
  }
  return true;
#else
  (void)encoder;
  return false;
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPUSharedTexture::CopyFromRenderWindow()
{
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  auto& internals = *this->Internals;
  vtkWebGPURenderWindow* renderWindow = internals.RenderWindow;
  if (renderWindow == nullptr || !this->IsImportedOnDeviceOf(renderWindow))
  {
    return false;
  }
  WGPUTexture source = renderWindow->GetOffscreenColorAttachmentTexture();
  if (source == internals.Texture)
  {
    return true;
  }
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
  if (!this->BeginAccess(/*keepContents=*/false))
  {
    return false;
  }
  // The image may be in the memory of another shared texture, attached to the render window.
  const bool sourceAccessed = renderWindow->BeginColorAttachmentAccess();

  WGPUCommandEncoderDescriptor encoderDescriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  encoderDescriptor.label = WGPUStringView{ "vtkWebGPUSharedTexture copy", WGPU_STRLEN };
  WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(internals.Device, &encoderDescriptor);
  WGPUTexelCopyTextureInfo copySource = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  copySource.texture = source;
  WGPUTexelCopyTextureInfo copyDestination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  copyDestination.texture = internals.Texture;
  const WGPUExtent3D extent = { internals.Width, internals.Height, 1 };
  wgpuCommandEncoderCopyTextureToTexture(encoder, &copySource, &copyDestination, &extent);
  const bool madeOpaque = this->EncodeOpaque(encoder);
  WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
  renderWindow->FlushCommandBuffers(1, &commands);
  wgpuCommandBufferRelease(commands);
  wgpuCommandEncoderRelease(encoder);

  if (sourceAccessed)
  {
    renderWindow->EndColorAttachmentAccess();
  }
  if (!this->EndAccess())
  {
    return false;
  }
  if (internals.Kind == vtkInternals::MemoryKind::OpaqueFD && internals.VkSemaphoreFD < 0)
  {
    vtkErrorMacro(<< "Failed to copy the image into the shared memory.");
    return false;
  }
  renderWindow->WaitForCompletion();
  return madeOpaque;
#else
  return false;
#endif
}

//------------------------------------------------------------------------------
int vtkWebGPUSharedTexture::TakeVkSemaphoreFD()
{
  const int fd = this->Internals->VkSemaphoreFD;
  this->Internals->VkSemaphoreFD = -1;
  return fd;
}

//------------------------------------------------------------------------------
int vtkWebGPUSharedTexture::GetVkImageLayout() const
{
  return this->Internals->VkImageLayout;
}

//------------------------------------------------------------------------------
void vtkWebGPUSharedTexture::ReleaseResources()
{
  auto& internals = *this->Internals;
  if (vtkWebGPURenderWindow* renderWindow = internals.RenderWindow)
  {
    if (renderWindow->GetAttachedSharedTexture() == this)
    {
      renderWindow->DetachSharedTexture();
      if (renderWindow->GetAttachedSharedTexture() == this)
      {
        return;
      }
    }
  }
  if (internals.Texture != nullptr)
  {
    wgpuTextureRelease(internals.Texture);
    internals.Texture = nullptr;
  }
#if VTK_WEBGPU_SHARED_TEXTURE_MEMORY
  if (internals.Memory != nullptr)
  {
    if (const SharedTextureMemoryProcs* procs = GetSharedTextureMemoryProcs())
    {
      procs->Release(internals.Memory);
    }
    internals.Memory = nullptr;
  }
#endif
  CloseFD(internals.VkSemaphoreFD);
  internals.VkImageLayout = 0;
  internals.RenderWindow = nullptr;
  internals.Device = nullptr;
  internals.Kind = vtkInternals::MemoryKind::None;
  internals.Width = 0;
  internals.Height = 0;
  internals.ContentsInitialized = false;
  internals.Accessed = false;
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
