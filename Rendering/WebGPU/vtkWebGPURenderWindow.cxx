// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPURenderWindow.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUComputePassInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUImplExtensions.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPUProcLoader.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkCollectionRange.h"
#include "vtkFloatArray.h"
#include "vtkHardwareWindow.h"
#include "vtkImageData.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkPointData.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkTypeUInt32Array.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUCommandEncoderDebugGroup.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUDeepFramebuffer.h"
#include "vtkWebGPUHelpers.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUSharedTexture.h"
#if !defined(__EMSCRIPTEN__)
#ifdef _WIN32
#include "vtkWin32HardwareWindow.h"
#elif __APPLE__
#include "vtkCocoaHardwareWindow.h"
#elif VTK_USE_Wayland
#include "vtkWaylandHardwareWindow.h"
#elif VTK_USE_X
#include "vtkXlibHardwareWindow.h"
#include <unistd.h> // for close()
#endif              // _WIN32, __APPLE__, VTK_USE_Wayland, Xlib
#else               // __EMSCRIPTEN__
#include "vtkWebAssemblyHardwareWindow.h"
#endif // !__EMSCRIPTEN__

#include "vtksys/SystemTools.hxx"

#include "CopyDepthTextureToBuffer.h"
#include "StereoCompositor.h"
#include "vtkColorCopySlang.h"
#include "vtkCopyDepthTextureToBufferSlang.h"

#include <algorithm>
#include <cstdint>
#include <future> // for std::async
#include <sstream>
#include <type_traits>

#if defined(__EMSCRIPTEN__)
#include "emscripten/version.h"
#endif

VTK_ABI_NAMESPACE_BEGIN

namespace
{
//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& GetColorCopyProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkColorCopySlang,
    { "vertexMain", "fragmentMain" } };
  return program;
}

//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& GetDepthCopyProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkCopyDepthTextureToBufferSlang,
    { "computeMain" } };
  return program;
}
}

//------------------------------------------------------------------------------
vtkWebGPURenderWindow::vtkWGPUUserStagingPixelData::vtkWGPUUserStagingPixelData()
  : Origin(WGPU_ORIGIN_3D_INIT)
  , Extent(WGPU_EXTENT_3D_INIT)
  , Layout(WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT)
{
}

#define vtkWebGPUCheckUnconfiguredWithReturn(renderWindow, retVal)                                 \
  do                                                                                               \
  {                                                                                                \
    if (renderWindow->WGPUConfiguration == nullptr)                                                \
    {                                                                                              \
      vtkErrorWithObjectMacro(                                                                     \
        renderWindow, << "This render window is not configured to use webgpu. Please call "        \
                         "vtkWebGPURenderWindow::SetWGPUConfiguration().");                        \
      return retVal;                                                                               \
    }                                                                                              \
  } while (0)

#define vtkWebGPUCheckUnconfigured(renderWindow)                                                   \
  do                                                                                               \
  {                                                                                                \
    if (renderWindow->WGPUConfiguration == nullptr)                                                \
    {                                                                                              \
      vtkErrorWithObjectMacro(                                                                     \
        renderWindow, << "This render window is not configured to use webgpu. Please call "        \
                         "vtkWebGPURenderWindow::SetWGPUConfiguration().");                        \
      return;                                                                                      \
    }                                                                                              \
  } while (0)

namespace
{
// Match the WGSL uniform layout, including the vec4 stride of the lookup table.
struct StereoOptions
{
  std::uint32_t Mode;
  std::uint32_t LeftMask;
  std::uint32_t RightMask;
  std::uint32_t Padding;
  std::uint32_t Anaglyph[256][4];
};
static_assert(sizeof(StereoOptions) == 4112);

struct InternalMapTextureAsyncData
{
  // Buffer currently being mapped
  vtkWebGPU::Buffer buffer;
  // Label of the buffer currently being mapped. Used for printing errors
  std::string bufferLabel;
  // Size of the buffer being mapped in bytes
  vtkIdType byteSize;

  // Userdata passed to userCallback. This is typically the structure that contains the CPU-side
  // buffer into which the data of the mapped buffer will be copied
  void* userData;

  // Bytes per row of the padded buffer that contains the mapped texture data
  int bytesPerRow;
  // Callback given by the user
  vtkWebGPURenderWindow::TextureMapCallback userCallback;
  // Used to hand `buffer`'s reference back once the map callback has returned.
  vtkWeakPointer<vtkWebGPUConfiguration> configuration;
};
}

vtkStandardNewMacro(vtkWebGPURenderWindow);
//------------------------------------------------------------------------------
vtkWebGPURenderWindow::vtkWebGPURenderWindow()
{
  this->ScreenSize[0] = 0;
  this->ScreenSize[1] = 0;
  this->Size[0] = 300;
  this->Size[1] = 300;
  this->WGPUConfiguration = vtk::TakeSmartPointer(vtkWebGPUConfiguration::New());
}

//------------------------------------------------------------------------------
vtkWebGPURenderWindow::~vtkWebGPURenderWindow()
{
  this->Finalize();
  this->ReleaseGraphicsResources(this);

  vtkRenderer* renderer;
  vtkCollectionSimpleIterator rit;
  this->Renderers->InitTraversal(rit);
  while ((renderer = this->Renderers->GetNextRenderer(rit)))
  {
    renderer->SetRenderWindow(nullptr);
  }
  this->SetHardwareWindow(nullptr);
  this->WGPUConfiguration = nullptr;
}

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPURenderWindow::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::WGPUInit()
{
  vtkDebugMacro(<< __func__ << " Initialized=" << this->Initialized);
  vtkWebGPUCheckUnconfiguredWithReturn(this, false);
  if (!this->WGPUConfiguration->Initialize())
  {
    return false;
  }
  if (this->WindowName == std::string("Visualization Toolkit"))
  {
    std::string windowNameWithBackend = this->MakeDefaultWindowNameWithBackend();
    this->SetWindowName(windowNameWithBackend.c_str());
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SetCustomSurfaceDescriptor(const WGPUSurfaceDescriptor* descriptor)
{
  this->CustomSurfaceDescriptor = descriptor;
}

//------------------------------------------------------------------------------
const WGPUSurfaceDescriptor* vtkWebGPURenderWindow::GetCustomSurfaceDescriptor() const
{
  return this->CustomSurfaceDescriptor;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateSurface()
{
  vtkWebGPUCheckUnconfigured(this);

  WGPUInstance instance = this->WGPUConfiguration->GetInstance();
  if (instance == nullptr)
  {
    vtkErrorMacro(<< "Cannot create surface because WebGPU instance is not ready!");
    return;
  }

  // Use custom surface descriptor if provided, bypassing hardware window entirely
  if (this->CustomSurfaceDescriptor != nullptr)
  {
    this->Surface = wgpuInstanceCreateSurface(instance, this->CustomSurfaceDescriptor);
    return;
  }

  // Create surface from hardware window
  if (this->HardwareWindow == nullptr)
  {
    return;
  }

  this->Surface = this->CreateSurfaceFromHardwareWindow(instance);
}

//------------------------------------------------------------------------------
WGPUSurface vtkWebGPURenderWindow::CreateSurfaceFromHardwareWindow(WGPUInstance instance)
{
#ifdef __EMSCRIPTEN__
  if (auto* wasmhw = vtkWebAssemblyHardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector htmlSurfDesc =
      VTK_WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    htmlSurfDesc.selector = WGPUStringView{ wasmhw->GetCanvasSelector(), WGPU_STRLEN };
    WGPUSurfaceDescriptor surfDesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    surfDesc.label = WGPUStringView{ "VTK HTML5 surface", WGPU_STRLEN };
    surfDesc.nextInChain = &htmlSurfDesc.chain;
    return wgpuInstanceCreateSurface(instance, &surfDesc);
  }
#elif _WIN32
  if (auto* win32hw = vtkWin32HardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    WGPUSurfaceSourceWindowsHWND winSurfDesc = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    winSurfDesc.hwnd = win32hw->GetWindowId();
    winSurfDesc.hinstance = win32hw->GetApplicationInstance();
    WGPUSurfaceDescriptor surfDesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    surfDesc.label = WGPUStringView{ "VTK Win32 surface", WGPU_STRLEN };
    surfDesc.nextInChain = &winSurfDesc.chain;
    return wgpuInstanceCreateSurface(instance, &surfDesc);
  }
#elif defined VTK_USE_Wayland
  if (auto* waylandhw = vtkWaylandHardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    WGPUSurfaceSourceWaylandSurface waylandSurfDesc = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
    waylandSurfDesc.surface = waylandhw->GetWindowId();
    waylandSurfDesc.display = waylandhw->GetDisplayId();
    WGPUSurfaceDescriptor surfDesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    surfDesc.label = WGPUStringView{ "VTK Wayland surface", WGPU_STRLEN };
    surfDesc.nextInChain = &waylandSurfDesc.chain;
    return wgpuInstanceCreateSurface(instance, &surfDesc);
  }
#elif defined __APPLE__
  if (auto* cocoahw = vtkCocoaHardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    WGPUSurfaceSourceMetalLayer metalSurfDesc = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
    metalSurfDesc.layer = reinterpret_cast<void*>(cocoahw->GetMetalLayer());
    WGPUSurfaceDescriptor surfDesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    surfDesc.label = WGPUStringView{ "VTK Cocoa surface", WGPU_STRLEN };
    surfDesc.nextInChain = &metalSurfDesc.chain;
    return wgpuInstanceCreateSurface(instance, &surfDesc);
  }
#else // Xlib
  if (auto* xlibhw = vtkXlibHardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    xlibhw->SetWindowName("VTK Xlib window");
    WGPUSurfaceSourceXlibWindow xlibSurfDesc = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
    xlibSurfDesc.display = xlibhw->GetDisplayId();
    xlibSurfDesc.window = xlibhw->GetWindowId();
    WGPUSurfaceDescriptor surfDesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    surfDesc.label = WGPUStringView{ "VTK Xlib surface", WGPU_STRLEN };
    surfDesc.nextInChain = &xlibSurfDesc.chain;
    return wgpuInstanceCreateSurface(instance, &surfDesc);
  }
#endif

  return nullptr;
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::PresentsToSurface()
{
#if defined(__EMSCRIPTEN__)
  return true;
#else
  // A window that is not shown has nothing to present, and presenting would wait for
  // the display's next refresh. An external presentation target is presented to anyway.
  return this->ShowWindow || this->CustomSurfaceDescriptor != nullptr ||
    (this->HardwareWindow != nullptr && this->HardwareWindow->IsExternallyOwned());
#endif
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::RendersOffScreenOnly()
{
  // An external presentation target exists whether or not we render into it, so
  // skipping the surface would only leave it blank.
  if (this->CustomSurfaceDescriptor != nullptr)
  {
    return false;
  }
  if (this->HardwareWindow != nullptr && this->HardwareWindow->IsExternallyOwned())
  {
    return false;
  }
  return !this->ShowWindow && this->UseOffScreenBuffers;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::Initialize()
{
  if (this->WGPUUnavailable)
  {
    return;
  }
  // Instantiating the hardware window acquires no OS resources and lets the
  // decision below ask it what kind of view it is. Released again when it turns
  // out nothing will be presented.
  const bool hadHardwareWindow = this->HardwareWindow != nullptr;
  if (this->CustomSurfaceDescriptor == nullptr && !hadHardwareWindow)
  {
    this->SetHardwareWindow(vtk::TakeSmartPointer(vtkHardwareWindow::New()));
  }
  const bool offScreenOnly = this->RendersOffScreenOnly();
  if (offScreenOnly && !hadHardwareWindow)
  {
    this->SetHardwareWindow(nullptr);
  }
  const bool createWindow = this->CustomSurfaceDescriptor == nullptr && !offScreenOnly;
#if !defined(__EMSCRIPTEN__)
  // The library load does not need the window, so overlap the two. WGPUInit() joins
  // this before its first call into the implementation.
  std::future<void> implementationLoad;
  if (createWindow)
  {
    implementationLoad = std::async(
      std::launch::async, []() { static_cast<void>(vtkWebGPUProcLoader::GetInstance()); });
  }
#endif
  if (createWindow)
  {
    this->CreateAWindow();
  }
#if !defined(__EMSCRIPTEN__)
  if (implementationLoad.valid())
  {
    implementationLoad.wait();
  }
#endif
  if (!this->WGPUInit())
  {
    vtkErrorMacro(<< "WebGPU could not be initialized, so this render window does not render.");
    this->WGPUUnavailable = true;
    return;
  }
  if (!offScreenOnly)
  {
    this->CreateSurface();
  }
  this->ConfigureSurface();
  this->CreateOffscreenColorAttachment();
  this->CreateIdsAttachment();
  this->CreateDepthStencilAttachment();
  if (this->Surface != nullptr)
  {
    this->CreateColorCopyPipeline();
  }
  this->InitializeRendererComputePipelines();

  this->Initialized = true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::Finalize()
{
  this->WGPUFinalize();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::WGPUFinalize()
{
  vtkDebugMacro(<< __func__ << " Initialized=" << this->Initialized);
  vtkWebGPUCheckUnconfigured(this);
  if (!this->Initialized)
  {
    return;
  }
  this->ReleaseGraphicsResources(this);

  // x11 display cleanup ordering
  //
  // NVIDIA's Vulkan driver defers GLX extension initialization until device
  // destruction time. During this deferred initialization, the driver modifies
  // X11 Display state (e.g., registering close_display handlers). If the Display
  // is already closed before Vulkan finalization, the driver attempts to access
  // freed memory, causing a segmentation fault in XCloseDisplay().
  //
  // Minimal repro example shared with NVIDIA: https://github.com/sankhesh/nvidia-vulkan-reproducer
  //
  // The correct cleanup sequence on X11 is:
  //   1. DestroyWindow()    — destroy the X11 window (keep Display open)
  //   2. FinalizeDevice()   — destroy Vulkan device/adapter; instance stays alive
  //                           so the ICD shared library remains loaded
  //   3. CloseDisplay()     — call XCloseDisplay() while the ICD is still in memory
  //                           (its close_display handlers are therefore still valid)
  //   4. Finalize()         — destroy the Vulkan instance; the Vulkan loader
  //                           dlclose()s the ICD — Display already closed, safe
  //
  // We prevent DestroyWindow() from also closing the Display (it would, because
  // vtkXlibHardwareWindow::Destroy() always calls CloseDisplay() at its end) by
  // temporarily setting OwnDisplay=false before the call and restoring it after.
  // The destructor's guard (WindowId != 0) would skip CloseDisplay() anyway since
  // DestroyWindow() zeroes WindowId, so we must call CloseDisplay() explicitly.

#if defined(VTK_USE_X)
  bool savedOwnDisplay = false;
  bool isNVIDIA = false; // queried now, before the adapter is destroyed
  vtkXlibHardwareWindow* xlibWindowPtr = nullptr;
  if (auto xlibWindow = vtkXlibHardwareWindow::SafeDownCast(this->HardwareWindow))
  {
    xlibWindowPtr = xlibWindow;
    savedOwnDisplay = xlibWindow->GetOwnDisplay();
    isNVIDIA = this->WGPUConfiguration->IsNVIDIAGPUInUse();
    // Prevent DestroyWindow() → Destroy() → CloseDisplay() from firing.
    xlibWindow->SetOwnDisplay(false);
  }
#endif // VTK_USE_X

  // Destroy the X11 window (Display connection is still open).
  this->DestroyWindow();

  // Destroy Vulkan device/adapter; keep the instance alive so the ICD
  // library (and its close_display handlers) remain loaded in memory.
  this->WGPUConfiguration->FinalizeDevice();

  // Close the Display.
  //
  // === Begin workaround ===
  // Instead of XCloseDisplay(), close the socket file descriptor
  // directly. The X server sees the EOF and immediately releases the client
  // slot (freeing the server-side slot and the per-process OS FD), but Xlib
  // never iterates its close_display handler list — so the NVIDIA handler is
  // never called. We clear DisplayId to prevent any later Xlib use.
  //
  // When the issue is fixed in the nvidia driver, remove the if/else below and
  // replace with the unconditional call that is already used for non-NVIDIA:
  //
  //   if (xlibWindowPtr && savedOwnDisplay)
  //   {
  //     xlibWindowPtr->SetOwnDisplay(true);
  //     xlibWindowPtr->CloseDisplay();
  //   }
  //
  // Also remove the isNVIDIA variable above and the <unistd.h> include.
#if defined(VTK_USE_X)
  if (xlibWindowPtr && savedOwnDisplay)
  {
    if (isNVIDIA)
    {
      Display* dpy = xlibWindowPtr->GetDisplayId();
      if (dpy)
      {
        close(ConnectionNumber(dpy));
        xlibWindowPtr->SetDisplayId(static_cast<void*>(nullptr));
      }
    }
    else
    {
      xlibWindowPtr->SetOwnDisplay(true);
      xlibWindowPtr->CloseDisplay();
    }
  }
  // === End workaround ===
#endif // VTK_USE_X

  // Finally, release the Vulkan instance — triggers vkDestroyInstance() and
  // unloads the ICD. Display is already closed so no dangling handler fires.
  this->WGPUConfiguration->Finalize();

  this->Initialized = false;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::Render()
{
  vtkDebugMacro(<< __func__);
  if (this->WGPUUnavailable)
  {
    return;
  }
  if (this->InRender || this->InAbortCheck)
  {
    return;
  }

  // Keep the frame boundary guarded while resize observers and hardware synchronization run.
  this->InRender = 1;
  if (this->HasPendingSize)
  {
    this->HasPendingSize = false;
    this->Superclass::SetSize(this->PendingSize[0], this->PendingSize[1]);
  }

  if (this->HardwareWindow != nullptr)
  {
    this->SyncWithHardware();
    this->HardwareWindow->Render();
  }
  this->InRender = 0;
  this->FrameStartTime.Modified();
  this->Superclass::Render();
}

bool vtkWebGPURenderWindow::RenderWithCheckedDeepFramebuffer(int maxFrames)
{
  if (this->InRender || this->StereoRender || maxFrames < 1 || maxFrames > 16)
  {
    vtkErrorMacro(<< "Checked deep framebuffer rendering requires a non-reentrant mono render "
                     "and maxFrames between 1 and 16.");
    return false;
  }
  for (int frame = 0; frame < maxFrames; ++frame)
  {
    this->Render();
    if (this->AbortRender || !this->Initialized)
    {
      return false;
    }
    bool complete = true;
    for (auto renderer : vtk::Range(this->Renderers))
    {
      auto* webgpu = vtkWebGPURenderer::SafeDownCast(renderer);
      if (!webgpu || !webgpu->GetDraw())
      {
        continue;
      }
      const int status = webgpu->ReadDeepFramebufferStatistics(true);
      if (status == vtkWebGPUDeepFramebuffer::Complete)
      {
        continue;
      }
      auto* framebuffer = webgpu->GetDeepFramebuffer();
      if (status != vtkWebGPUDeepFramebuffer::FragmentPoolOverflow ||
        !framebuffer->GetAutoResize() ||
        framebuffer->GetFragmentNodeCapacity() >= framebuffer->GetMaximumFragmentNodeCapacity())
      {
        vtkWarningMacro(<< "Incomplete deep framebuffer (status " << status
                        << "); configured limits prevent a complete image.");
        return false;
      }
      complete = false;
    }
    if (complete)
    {
      return true;
    }
  }
  vtkWarningMacro(<< "Deep framebuffer recovery exceeded " << maxFrames << " frames.");
  return false;
}

//------------------------------------------------------------------------------
WGPURenderPassEncoder vtkWebGPURenderWindow::NewRenderPass(WGPURenderPassDescriptor& descriptor)
{
  if (this->CommandEncoder)
  {
    return wgpuCommandEncoderBeginRenderPass(this->CommandEncoder, &descriptor);
  }
  else
  {
    vtkErrorMacro(<< "Cannot create a new render pass because CommandEncoder is null!");
    return nullptr;
  }
}

//------------------------------------------------------------------------------
WGPURenderBundleEncoder vtkWebGPURenderWindow::NewRenderBundleEncoder(
  WGPURenderBundleEncoderDescriptor& descriptor)
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, nullptr);
  if (auto device = this->WGPUConfiguration->GetDevice())
  {
    return wgpuDeviceCreateRenderBundleEncoder(device, &descriptor);
  }
  else
  {
    vtkErrorMacro(<< "Cannot create a render bundle encoder because WebGPU device is not ready!");
    return nullptr;
  }
}

//------------------------------------------------------------------------------
WGPUCommandEncoder vtkWebGPURenderWindow::GetCommandEncoder()
{
  return this->CommandEncoder;
}

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPURenderWindow::GetOffscreenColorAttachmentView()
{
  return this->ColorAttachment.View;
}

//------------------------------------------------------------------------------
WGPUTexture vtkWebGPURenderWindow::GetOffscreenColorAttachmentTexture()
{
  return this->ColorAttachment.Texture;
}

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPURenderWindow::GetHardwareSelectorAttachmentView()
{
  return this->IdsAttachment.View;
}

void vtkWebGPURenderWindow::GetOffscreenColorAttachmentSize(int size[2])
{
  size[0] = this->ColorAttachment.Texture
    ? static_cast<int>(wgpuTextureGetWidth(this->ColorAttachment.Texture))
    : 0;
  size[1] = this->ColorAttachment.Texture
    ? static_cast<int>(wgpuTextureGetHeight(this->ColorAttachment.Texture))
    : 0;
}

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPURenderWindow::GetDepthStencilView()
{
  return this->DepthStencilAttachment.View;
}

//------------------------------------------------------------------------------
WGPUTexture vtkWebGPURenderWindow::GetDepthStencilTexture()
{
  return this->DepthStencilAttachment.Texture;
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderWindow::GetDepthStencilFormat()
{
  return this->DepthStencilAttachment.Format;
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::HasStencil()
{
  return this->DepthStencilAttachment.HasStencil;
}

//------------------------------------------------------------------------------
WGPUDevice vtkWebGPURenderWindow::GetDevice()
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, nullptr);
  return this->WGPUConfiguration->GetDevice();
}

//------------------------------------------------------------------------------
WGPUAdapter vtkWebGPURenderWindow::GetAdapter()
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, nullptr);
  return this->WGPUConfiguration->GetAdapter();
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderWindow::GetPreferredSurfaceTextureFormat()
{
  return this->PreferredSurfaceTextureFormat;
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderWindow::GetPreferredSelectorIdsTextureFormat()
{
  return this->PreferredSelectorIdsTextureFormat;
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderWindow::GetOffscreenColorTextureFormat()
{
  return this->OffscreenColorTextureFormat;
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeRenderTexture>
vtkWebGPURenderWindow::AcquireDepthBufferRenderTexture()
{
  if (!this->Initialized)
  {
    vtkLog(ERROR,
      "You must call vtkRenderWindow::Initialize() before acquiring a render texture from the "
      "RenderWindow.");
    return nullptr;
  }

  vtkSmartPointer<vtkWebGPUComputeRenderTexture> texture =
    vtkSmartPointer<vtkWebGPUComputeRenderTexture>::New();

  int* dims = this->GetSize();

  texture->SetSize(dims[0], dims[1]);
  texture->SetMode(vtkWebGPUComputeTexture::TextureMode::READ_ONLY);
  texture->SetSampleType(vtkWebGPUComputeTexture::TextureSampleType::DEPTH);
  texture->SetAspect(vtkWebGPUComputeTextureView::TextureViewAspect::ASPECT_DEPTH);
  texture->SetLabel("Depth buffer render texture");
  texture->SetType(vtkWebGPUComputeRenderTexture::RenderTextureType::DEPTH_BUFFER);
  texture->SetWebGPUTexture(this->DepthStencilAttachment.Texture);
  texture->SetFormat(vtkWebGPUComputeTexture::TextureFormat::DEPTH_24_PLUS_8_STENCIL);

  this->ComputeRenderTextures.push_back(texture);

  return texture;
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeRenderTexture>
vtkWebGPURenderWindow::AcquireFramebufferRenderTexture()
{
  vtkSmartPointer<vtkWebGPUComputeRenderTexture> texture =
    vtkSmartPointer<vtkWebGPUComputeRenderTexture>::New();

  int* dims = this->GetSize();

  texture->SetSize(dims[0], dims[1]);
  texture->SetFormat(vtkWebGPUTextureDeviceResource::TextureFormat::RGBA8_UNORM);
  texture->SetSampleType(vtkWebGPUComputeTexture::TextureSampleType::FLOAT);
  texture->SetLabel("Framebuffer render texture");
  texture->SetType(vtkWebGPUComputeRenderTexture::RenderTextureType::COLOR_BUFFER);
  texture->SetMode(vtkWebGPUComputeRenderTexture::TextureMode::WRITE_ONLY_STORAGE);
  texture->SetWebGPUTexture(this->ColorAttachment.Texture);
  texture->SetAspect(vtkWebGPUComputeTextureView::TextureViewAspect::ASPECT_ALL);

  this->ComputeRenderTextures.push_back(texture);

  return texture;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateCommandEncoder()
{
  vtkWebGPUCheckUnconfigured(this);
  WGPUCommandEncoderDescriptor encDesc = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  encDesc.label = WGPUStringView{ "vtkWebGPURenderWindow::CommandEncoder", WGPU_STRLEN };
  if (auto device = this->WGPUConfiguration->GetDevice())
  {
    vtkWebGPU::ReleaseAndNull(this->CommandEncoder, wgpuCommandEncoderRelease);
    this->CommandEncoder = wgpuDeviceCreateCommandEncoder(device, &encDesc);
  }
  else
  {
    vtkErrorMacro(
      << "Cannot create a command encoder because a WebGPU device has not been initialized!");
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::InitializeRendererComputePipelines()
{
  for (auto renderer : vtk::Range(this->Renderers))
  {
    if (vtkWebGPURenderer* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
    {
      wgpuRenderer->ConfigureComputePipelines();
    }
    else
    {
      vtkWarningMacro(<< "Renderer is not a vtkWebGPURenderer. Cannot initialize compute "
                         "pipelines. Please ensure object factory preferences include "
                         "'RenderingBackend=WebGPU'.");
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SubmitCommandBuffer(int count, WGPUCommandBuffer* commandBuffer)
{
  this->FlushCommandBuffers(count, commandBuffer);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ConfigureSurface()
{
  vtkDebugMacro(<< __func__ << '(' << this->Size[0] << ',' << this->Size[1] << ')');
  vtkWebGPUCheckUnconfigured(this);
  if (this->Surface == nullptr)
  {
    // Nothing to present to. The attachments still take their size from here.
    this->SurfaceConfiguredSize[0] = this->Size[0];
    this->SurfaceConfiguredSize[1] = this->Size[1];
    return;
  }
  // Configure the surface.
  WGPUSurfaceCapabilities capabilities = WGPU_SURFACE_CAPABILITIES_INIT;
  wgpuSurfaceGetCapabilities(this->Surface, this->GetAdapter(), &capabilities);
  if (capabilities.formatCount > 0)
  {
    WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.device = WGPUDevice(this->GetDevice());
    config.width = this->Size[0];
    config.height = this->Size[1];
    config.presentMode =
      WGPUPresentMode_Fifo; // fallback. this stalls GetCurrentTexture to VSync interval
    for (std::size_t i = 0; i < capabilities.presentModeCount; ++i)
    {
      if (capabilities.presentModes[i] == WGPUPresentMode_Mailbox)
      {
        config.presentMode = WGPUPresentMode_Mailbox;
        break;
      }
    }
    for (std::size_t i = 0; i < capabilities.formatCount; ++i)
    {
      config.format = capabilities.formats[i];
      // prefer BGRA8Unorm
      if (config.format == WGPUTextureFormat_BGRA8Unorm)
      {
        break;
      }
    }
    wgpuSurfaceConfigure(this->Surface, &config);
    this->PreferredSurfaceTextureFormat = static_cast<WGPUTextureFormat>(config.format);
    this->SurfaceConfiguredSize[0] = this->Size[0];
    this->SurfaceConfiguredSize[1] = this->Size[1];
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::UnconfigureSurface()
{
  vtkDebugMacro(<< __func__);
  if (this->Surface == nullptr)
  {
    return;
  }
  wgpuSurfaceUnconfigure(this->Surface);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateDepthStencilAttachment()
{
  vtkDebugMacro(<< __func__ << '(' << this->SurfaceConfiguredSize[0] << ','
                << this->SurfaceConfiguredSize[1] << ')');
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot create a depth stencil texture because WebGPU device is not ready!");
    return;
  }
  // TODO:
  // setup basic depth attachment
  // todo: verify device supports this depth and stencil format in feature set
  this->DepthStencilAttachment.HasStencil = true;

  const std::string textureLabel = "DepthStencil-" + this->GetObjectDescription();
  WGPUTextureDescriptor textureDesc = WGPU_TEXTURE_DESCRIPTOR_INIT;
  textureDesc.label = vtkWebGPUMakeStringView(textureLabel);
  textureDesc.dimension = WGPUTextureDimension_2D;
  textureDesc.size.width = this->SurfaceConfiguredSize[0];
  textureDesc.size.height = this->SurfaceConfiguredSize[1];
  textureDesc.size.depthOrArrayLayers = 1;
  textureDesc.sampleCount = 1;
  textureDesc.format = WGPUTextureFormat_Depth24PlusStencil8;
  textureDesc.mipLevelCount = 1;
  // TextureBinding here because we may want to use the depth buffer as a vtkWebComputeRenderTexture
  // (which will be bound to a compute shader)
  textureDesc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;

  // view
  WGPUTextureViewDescriptor textureViewDesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  textureViewDesc.dimension = WGPUTextureViewDimension_2D;
  textureViewDesc.format = textureDesc.format;
  textureViewDesc.baseMipLevel = 0;
  textureViewDesc.mipLevelCount = 1;
  textureViewDesc.baseArrayLayer = 0;
  textureViewDesc.arrayLayerCount = 1;
  // To be able to access the depth part of the depth-stencil buffer in a compute pipeline
  textureViewDesc.aspect = WGPUTextureAspect_All;

  if (auto texture = this->WGPUConfiguration->CreateTexture(textureDesc))
  {
    this->DepthStencilAttachment.Texture = texture;
    if (auto view = this->WGPUConfiguration->CreateView(texture, textureViewDesc))
    {
      this->DepthStencilAttachment.View = view;
      this->DepthStencilAttachment.Format = static_cast<WGPUTextureFormat>(textureDesc.format);
    }
    else
    {
      vtkErrorMacro(<< "Failed to create a texture view for depth stencil attachment using texture "
                    << texture);
    }
  }
  else
  {
    vtkErrorMacro(<< "Failed to create a texture for depth stencil attachment using device "
                  << device);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DestroyDepthStencilAttachment()
{
  vtkDebugMacro(<< __func__);
  vtkWebGPU::ReleaseAndNull(this->DepthStencilAttachment.View, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(this->DepthStencilAttachment.Texture, wgpuTextureRelease);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateOffscreenColorAttachment()
{
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(
      << "Cannot create offscreen color attachments because WebGPU device is not ready!");
    return;
  }
  // must match swapchain's dimensions as we'll eventually sample from this.
  WGPUExtent3D textureExtent = WGPU_EXTENT_3D_INIT;
  textureExtent.depthOrArrayLayers = 1;
  textureExtent.width = this->SurfaceConfiguredSize[0];
  textureExtent.height = this->SurfaceConfiguredSize[1];

  // Color attachment
  const std::string textureLabel = "OffscreenColor-" + this->GetObjectDescription();
  WGPUTextureDescriptor textureDesc = WGPU_TEXTURE_DESCRIPTOR_INIT;
  textureDesc.label = vtkWebGPUMakeStringView(textureLabel);
  textureDesc.size = textureExtent;
  textureDesc.mipLevelCount = 1;
  textureDesc.sampleCount = 1;
  textureDesc.dimension = WGPUTextureDimension_2D;
  textureDesc.format = this->GetOffscreenColorTextureFormat();
  textureDesc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding |
    WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_StorageBinding;
  textureDesc.viewFormatCount = 0;
  textureDesc.viewFormats = nullptr;

  // view
  WGPUTextureViewDescriptor textureViewDesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  textureViewDesc.dimension = WGPUTextureViewDimension_2D;
  textureViewDesc.format = textureDesc.format;
  textureViewDesc.baseMipLevel = 0;
  textureViewDesc.mipLevelCount = 1;
  textureViewDesc.baseArrayLayer = 0;
  textureViewDesc.arrayLayerCount = 1;

  if (auto texture = this->WGPUConfiguration->CreateTexture(textureDesc))
  {
    this->OwnColorAttachment.Texture = texture;
    if (auto view = this->WGPUConfiguration->CreateView(texture, textureViewDesc))
    {
      this->OwnColorAttachment.View = view;
      this->OwnColorAttachment.Format = static_cast<WGPUTextureFormat>(textureDesc.format);
    }
    else
    {
      vtkErrorMacro(<< "Failed to create a texture view for color attachment using texture "
                    << texture);
    }
  }
  else
  {
    vtkErrorMacro(<< "Failed to create a texture for color attachment using device " << device);
    return;
  }
  this->ColorAttachment =
    this->RendersIntoSharedTexture() ? this->SharedColorAttachment : this->OwnColorAttachment;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DestroyOffscreenColorAttachment()
{
  this->ColorAttachment.View = nullptr;
  this->ColorAttachment.Texture = nullptr;
  vtkWebGPU::ReleaseAndNull(this->OwnColorAttachment.View, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(this->OwnColorAttachment.Texture, wgpuTextureRelease);
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::RendersIntoSharedTexture()
{
  return this->AttachedSharedTexture != nullptr && this->SwapBuffers;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SelectColorAttachment()
{
  const vtkWGPUAttachment& selected =
    this->RendersIntoSharedTexture() ? this->SharedColorAttachment : this->OwnColorAttachment;
  if (this->ColorAttachment.Texture == selected.Texture)
  {
    return;
  }
  this->ColorAttachment = selected;
  if (this->Surface != nullptr)
  {
    this->CreateColorCopyPipeline();
  }
  this->RecreateComputeRenderTextures();
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::AttachSharedTexture(vtkWebGPUSharedTexture* texture)
{
  if (texture == nullptr || !this->Initialized || !texture->IsImportedOnDeviceOf(this))
  {
    vtkErrorMacro(<< "Cannot attach a shared texture that holds no memory imported for this render "
                     "window since it was initialized.");
    return false;
  }
  if (this->AttachedSharedTexture != nullptr && this->AttachedSharedTexture->IsAccessed())
  {
    vtkErrorMacro(<< "Cannot attach a shared texture during a render.");
    return false;
  }
  if (texture->GetWidth() != this->Size[0] || texture->GetHeight() != this->Size[1])
  {
    vtkErrorMacro(<< "Cannot attach a shared texture of size " << texture->GetWidth() << 'x'
                  << texture->GetHeight() << " to a render window of size " << this->Size[0] << 'x'
                  << this->Size[1] << '.');
    return false;
  }
  WGPUTextureUsage usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding |
    WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
  for (const auto& renderTexture : this->ComputeRenderTextures)
  {
    if (renderTexture->GetType() == vtkWebGPUComputeRenderTexture::RenderTextureType::COLOR_BUFFER)
    {
      usage |= WGPUTextureUsage_StorageBinding;
    }
  }
  if ((wgpuTextureGetUsage(texture->GetTexture()) & usage) != usage)
  {
    vtkErrorMacro(<< "Cannot attach the shared texture: its memory must allow rendering, sampling, "
                     "copies from and to it"
                  << ((usage & WGPUTextureUsage_StorageBinding) != 0 ? ", and storage." : "."));
    return false;
  }

  if (this->AttachedSharedTexture == texture)
  {
    this->SelectColorAttachment();
    return true;
  }
  WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  viewDescriptor.dimension = WGPUTextureViewDimension_2D;
  viewDescriptor.format = this->GetOffscreenColorTextureFormat();
  viewDescriptor.mipLevelCount = 1;
  viewDescriptor.arrayLayerCount = 1;
  WGPUTextureView view = this->WGPUConfiguration->CreateView(texture->GetTexture(), viewDescriptor);
  if (view == nullptr)
  {
    vtkErrorMacro(<< "Failed to create a texture view of the shared texture.");
    return false;
  }
  vtkWGPUAttachment previous = this->SharedColorAttachment;
  this->AttachedSharedTexture = texture;
  this->SharedColorAttachment.Texture = texture->GetTexture();
  wgpuTextureAddRef(this->SharedColorAttachment.Texture);
  this->SharedColorAttachment.View = view;
  this->SharedColorAttachment.Format = viewDescriptor.format;
  this->SelectColorAttachment();
  vtkWebGPU::ReleaseAndNull(previous.View, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(previous.Texture, wgpuTextureRelease);
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DetachSharedTexture()
{
  if (this->AttachedSharedTexture == nullptr)
  {
    return;
  }
  if (this->AttachedSharedTexture->IsAccessed())
  {
    vtkErrorMacro(<< "Cannot detach a shared texture during a render.");
    return;
  }
  this->AttachedSharedTexture = nullptr;
  this->SelectColorAttachment();
  vtkWebGPU::ReleaseAndNull(this->SharedColorAttachment.View, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(this->SharedColorAttachment.Texture, wgpuTextureRelease);
}

//------------------------------------------------------------------------------
vtkWebGPUSharedTexture* vtkWebGPURenderWindow::GetAttachedSharedTexture()
{
  return this->AttachedSharedTexture;
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::BeginColorAttachmentAccess()
{
  return this->AttachedSharedTexture != nullptr && !this->AttachedSharedTexture->IsAccessed() &&
    this->ColorAttachment.Texture == this->SharedColorAttachment.Texture &&
    this->AttachedSharedTexture->BeginAccess(/*keepContents=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::EndColorAttachmentAccess()
{
  this->AttachedSharedTexture->EndAccess();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateIdsAttachment()
{
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(
      << "Cannot create offscreen color attachments because WebGPU device is not ready!");
    return;
  }
  // must match swapchain's dimensions as we'll eventually sample from this.
  WGPUExtent3D textureExtent = WGPU_EXTENT_3D_INIT;
  textureExtent.depthOrArrayLayers = 1;
  textureExtent.width = this->SurfaceConfiguredSize[0];
  textureExtent.height = this->SurfaceConfiguredSize[1];

  // selector attachment for cell id
  const std::string textureLabel = "HardwareSelector-" + this->GetObjectDescription();
  WGPUTextureDescriptor textureDesc = WGPU_TEXTURE_DESCRIPTOR_INIT;
  textureDesc.label = vtkWebGPUMakeStringView(textureLabel);
  textureDesc.size = textureExtent;
  textureDesc.mipLevelCount = 1;
  textureDesc.sampleCount = 1;
  textureDesc.dimension = WGPUTextureDimension_2D;
  textureDesc.format = this->PreferredSelectorIdsTextureFormat;
  // Sampled too: a post-render step (vtkWebGPUSurfaceLIC) reads what a shader's hooks wrote.
  textureDesc.usage =
    WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | WGPUTextureUsage_TextureBinding;
  textureDesc.viewFormatCount = 0;
  textureDesc.viewFormats = nullptr;

  // view
  WGPUTextureViewDescriptor textureViewDesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  textureViewDesc.dimension = WGPUTextureViewDimension_2D;
  textureViewDesc.format = textureDesc.format;
  textureViewDesc.baseMipLevel = 0;
  textureViewDesc.mipLevelCount = 1;
  textureViewDesc.baseArrayLayer = 0;
  textureViewDesc.arrayLayerCount = 1;

  if (auto texture = this->WGPUConfiguration->CreateTexture(textureDesc))
  {
    this->IdsAttachment.Texture = texture;
    if (auto view = this->WGPUConfiguration->CreateView(texture, textureViewDesc))
    {
      this->IdsAttachment.View = view;
      this->IdsAttachment.Format = static_cast<WGPUTextureFormat>(textureDesc.format);
    }
    else
    {
      vtkErrorMacro(<< "Failed to create a texture view for color attachment using texture "
                    << texture);
    }
  }
  else
  {
    vtkErrorMacro(<< "Failed to create a texture for color attachment using device " << device);
    return;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DestroyIdsAttachment()
{
  vtkWebGPU::ReleaseAndNull(this->IdsAttachment.View, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(this->IdsAttachment.Texture, wgpuTextureRelease);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateColorCopyPipeline()
{
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot create full-screen-quad graphics pipeline because WebGPU device "
                     "is not ready!");
    return;
  }
  vtkWebGPU::BindGroupLayout bgl = vtkWebGPU::BindGroupLayout::Acquire(
    vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
      {
        // clang-format off
      { 0, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D, /*multiSampled=*/false }
        // clang-format on
      },
      std::string("ColorCopy-") + this->GetObjectDescription()));

  WGPUBindGroupLayout colorCopyBgl = bgl;
  vtkWebGPU::PipelineLayout pipelineLayout = vtkWebGPU::PipelineLayout::Acquire(
    vtkWebGPUPipelineLayoutInternals::MakeBasicPipelineLayout(device, &colorCopyBgl));
  // Labels are debugging aids and wgpu-native leaves every wgpu*SetLabel body as
  // `unimplemented!()`, which panics and aborts rather than returning an error.
  // The symbol is exported, so it has to be skipped by implementation, not by
  // whether it resolves.
  if (vtkWebGPUProcLoader* loader = vtkWebGPUProcLoader::GetInstance())
  {
    if (loader->GetImplementation() != vtkWebGPUProcLoader::WgpuNative)
    {
      wgpuPipelineLayoutSetLabel(
        pipelineLayout, WGPUStringView{ "FSQ Color Copy pipeline layout", WGPU_STRLEN });
    }
  }

  vtkWebGPU::ReleaseAndNull(this->ColorCopyRenderPipeline.BindGroup, wgpuBindGroupRelease);
  this->ColorCopyRenderPipeline.BindGroup = vtkWebGPUBindGroupInternals::MakeBindGroup(device, bgl,
    {
      // clang-formt off
      { 0, this->ColorAttachment.View }
      // clang-format on
    },
    std::string("ColorCopy-") + this->GetObjectDescription());

  const char* wgslSource = R"(
    struct VertexOutput {
      @builtin(position) position: vec4<f32>,
    }

    @vertex
    fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> VertexOutput {
      var output: VertexOutput;
      var coords: array<vec2<f32>, 4> = array<vec2<f32>, 4>(
        vec2<f32>(-1, -1), // bottom-left
        vec2<f32>(-1,  1), // top-left
        vec2<f32>( 1, -1), // bottom-right
        vec2<f32>( 1,  1)  // top-right
      );
      output.position = vec4<f32>(coords[vertex_id].xy, 1.0, 1.0);
      return output;
    }

    struct FragmentInput {
      @builtin(position) position: vec4<f32>,
    }

    @group(0) @binding(0) var fsqTexture: texture_2d<f32>;

    @fragment
    fn fragmentMain(fragment: FragmentInput) -> @location(0) vec4<f32> {
      let dims = textureDimensions(fsqTexture);
      let texCoord = vec2(u32(fragment.position.x), u32(fragment.position.y));
      let color = textureLoad(fsqTexture, texCoord, 0);
      return vec4<f32>(color);
    }
  )";
  this->ColorCopyRenderPipeline.Slang = vtkWebGPUSlangInternals::GetGlobalRequest();
  const char* shaderSource =
    vtkWebGPUSlangInternals::GetPassSource(this, GetColorCopyProgram(), {}, wgslSource,
      this->ColorCopyRenderPipeline.Slang, this->ColorCopyRenderPipeline.SlangError, "ColorCopy");

  const std::string pipelineLabel = "ColorCopy-" + this->GetObjectDescription();
  vtkWebGPURenderPipelineDescriptorInternals pipelineDesc;
  pipelineDesc.label = vtkWebGPUMakeStringView(pipelineLabel);
  pipelineDesc.layout = pipelineLayout;
  pipelineDesc.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  pipelineDesc.vertex.bufferCount = 0;
  pipelineDesc.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  pipelineDesc.cTargets[0].format = this->GetPreferredSurfaceTextureFormat();
  pipelineDesc.DisableDepthStencil();
  pipelineDesc.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;

  const auto pipelineKey = this->WGPUPipelineCache->GetPipelineKey((&pipelineDesc), shaderSource);
  if (this->ColorCopyRenderPipeline.Key != pipelineKey)
  {
    this->WGPUPipelineCache->CreateRenderPipeline((&pipelineDesc), this, shaderSource);
    this->ColorCopyRenderPipeline.Key = pipelineKey;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::RecreateComputeRenderTextures()
{
  vtkWebGPUCheckUnconfigured(this);

  for (const auto& renderTexture : this->ComputeRenderTextures)
  {
    int* dims = this->GetSize();

    // Updating the size of the texture
    renderTexture->SetSize(dims[0], dims[1]);

    // Updating the WebGPU texture used by the render texture since it has been recreated by the
    // window resize
    switch (renderTexture->GetType())
    {
      case vtkWebGPUComputeRenderTexture::RenderTextureType::DEPTH_BUFFER:
        renderTexture->SetWebGPUTexture(this->DepthStencilAttachment.Texture);
        break;

      case vtkWebGPUComputeRenderTexture::RenderTextureType::COLOR_BUFFER:
        renderTexture->SetWebGPUTexture(this->ColorAttachment.Texture);
        break;

      default:
        vtkLog(ERROR,
          "Unhandled ComputeRenderTexture type in "
          "vtkWebGPURenderWindow::RecreateComputeRenderTextures. This is an internal error.");
        break;
    }

    vtkWeakPointer<vtkWebGPUComputePass> associatedComputePass =
      renderTexture->GetAssociatedComputePass();

    if (associatedComputePass == nullptr)
    {
      vtkLog(WARNING,
        "The render texture with label \"" << renderTexture->GetLabel()
                                           << "\" didn't have an associated compute pass. Did "
                                              "you forget to add the render texture "
                                              "to a compute pass?");

      continue;
    }
    associatedComputePass->Internals->RecreateRenderTexture(renderTexture);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DestroyColorCopyPipeline()
{
  vtkWebGPU::ReleaseAndNull(this->ColorCopyRenderPipeline.BindGroup, wgpuBindGroupRelease);
  this->WGPUPipelineCache->DestroyRenderPipeline(this->ColorCopyRenderPipeline.Key);
  this->ColorCopyRenderPipeline.Key.clear();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::PostRenderComputePipelines()
{
  for (auto renderer : vtk::Range(this->Renderers))
  {
    vtkWebGPURenderer* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
    if (wgpuRenderer == nullptr)
    {
      // Probably not a wgpuRenderer

      continue;
    }

    wgpuRenderer->PostRenderComputePipelines();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::PostRasterizationRender()
{
  for (auto renderer : vtk::Range(this->Renderers))
  {
    vtkWebGPURenderer* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
    if (wgpuRenderer == nullptr)
    {
      // Probably not a wgpuRenderer

      continue;
    }

    wgpuRenderer->PostRasterizationRender();
  }
}

//------------------------------------------------------------------------------
vtkWebGPURenderWindow::ComponentMapping vtkWebGPURenderWindow::GetComponentMapping(
  WGPUTextureFormat cFormat, int desiredOutComponents)
{
  const auto format = static_cast<WGPUTextureFormat>(cFormat);
  switch (format)
  {
    case WGPUTextureFormat_RGBA8Unorm:
      return { { 0, 1, 2, 3 }, 4, desiredOutComponents, true };
    case WGPUTextureFormat_RGBA32Uint:
      return { { 0, 1, 2, 3 }, 4, desiredOutComponents, true };
    case WGPUTextureFormat_BGRA8Unorm:
      return { { 2, 1, 0, 3 }, 4, desiredOutComponents, true };
    default:
      vtkGenericWarningMacro(
        "GetComponentMapping: Unsupported texture format " << static_cast<int>(format) << ".");
      return { { -1, -1, -1, -1 }, 4, desiredOutComponents, false };
  }
}

//------------------------------------------------------------------------------
template <typename TOutput, typename TInput>
TOutput* vtkWebGPURenderWindow::GetTextureDataInternal(WGPUTexture texture,
  WGPUTextureFormat format, int x1, int y1, int x2, int y2,
  const ComponentMapping& componentMapping, std::function<TOutput(TInput)> converter /*=nullptr*/)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  uint32_t width = static_cast<uint32_t>(xMax - xMin + 1);
  uint32_t height = static_cast<uint32_t>(yMax - yMin + 1);

  WGPUOrigin3D origin = WGPU_ORIGIN_3D_INIT;
  origin.x = static_cast<std::uint32_t>(xMin);
  origin.y = this->FlipY(static_cast<std::uint32_t>(yMax));

  WGPUExtent3D extent = { width, height, 1 };

  if (this->GetDevice() == nullptr)
  {
    vtkErrorMacro(<< "Cannot read pixels because the WebGPU device is not ready.");
    return new TOutput[width * height * componentMapping.OutComponents]();
  }
  auto* result = new TOutput[width * height * componentMapping.OutComponents];

  bool mapped = false;
  auto* callbackData = new PixelReadbackCallbackData<TOutput, TInput>();
  callbackData->Mapped = &mapped;
  callbackData->Width = width;
  callbackData->Height = height;
  callbackData->Mapping = componentMapping;
  callbackData->Converter = converter;
  callbackData->OutputValues = result;

  auto onTextureMapped = [](const void* mappedValues, int bytesPerRow, void* userData)
  {
    auto* callbackDataPtr = reinterpret_cast<PixelReadbackCallbackData<TOutput, TInput>*>(userData);
    const auto& formatMapping = callbackDataPtr->Mapping;
    TOutput* dst = callbackDataPtr->OutputValues;
    const TInput* src = reinterpret_cast<const TInput*>(mappedValues);
    const vtkIdType stridePixels = bytesPerRow / (formatMapping.InComponents * sizeof(TInput));
    const std::uint32_t rowPixels = callbackDataPtr->Width;
    const int inComponents = formatMapping.InComponents;
    const int outComponents = formatMapping.OutComponents;
    if (!callbackDataPtr->Converter)
    {
      // Values are copied unchanged: whole rows when the texture's component order is
      // already the output's, a tight swizzle otherwise.
      bool sameLayout = std::is_same<TInput, TOutput>::value && inComponents == outComponents;
      for (int c = 0; c < outComponents; ++c)
      {
        sameLayout = sameLayout && formatMapping.Map[c] == c;
      }
      for (std::uint32_t y = 0; y < callbackDataPtr->Height; ++y)
      {
        const TInput* row = src + (callbackDataPtr->Height - y - 1) * stridePixels * inComponents;
        TOutput* out = dst + static_cast<vtkIdType>(y) * rowPixels * outComponents;
        if (sameLayout)
        {
          std::copy(row, row + static_cast<vtkIdType>(rowPixels) * inComponents, out);
          continue;
        }
        for (std::uint32_t x = 0; x < rowPixels; ++x)
        {
          for (int c = 0; c < outComponents; ++c)
          {
            out[x * outComponents + c] =
              static_cast<TOutput>(row[x * inComponents + formatMapping.Map[c]]);
          }
        }
      }
    }
    else
    {
      for (std::uint32_t y = 0; y < callbackDataPtr->Height; ++y)
      {
        const auto yFlipped = callbackDataPtr->Height - y - 1;
        for (std::uint32_t x = 0; x < rowPixels; ++x)
        {
          const vtkIdType pixelId = x + yFlipped * stridePixels;
          for (int c = 0; c < outComponents; ++c)
          {
            const auto value = src[pixelId * inComponents + formatMapping.Map[c]];
            (*dst++) = callbackDataPtr->Converter(value);
          }
        }
      }
    }
    *callbackDataPtr->Mapped = true;
    delete callbackDataPtr;
  };

  this->ReadTextureFromGPU(texture, format, 0,
    static_cast<WGPUTextureAspect>(WGPUTextureAspect_All), origin, extent, onTextureMapped,
    reinterpret_cast<void*>(callbackData));

  // Waiting for the queue is not enough. The map callback is delivered from
  // ProcessEvents, and the queue's work-done callback can be delivered in an
  // earlier ProcessEvents than the map, so WaitForCompletion alone can return
  // with the pixels still uncopied. That hands the caller a freshly allocated -
  // and therefore uninitialized - buffer, and the callback then writes into it
  // later, once the caller may well have freed it. Wait for the copy itself.
  this->WaitForCompletion();
  while (!mapped)
  {
    this->WGPUConfiguration->ProcessEvents();
  }
  return result;
}

//------------------------------------------------------------------------------
std::uint32_t vtkWebGPURenderWindow::FlipY(std::uint32_t y)
{
  return this->Size[1] - 1 - y;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ReadTextureFromGPU(WGPUTexture& cWgpuTexture, WGPUTextureFormat cFormat,
  std::size_t mipLevel, WGPUTextureAspect cAspect, WGPUOrigin3D cOffsets, WGPUExtent3D cExtents,
  TextureMapCallback callback, void* userData)
{
  WGPUTexture wgpuTexture = cWgpuTexture;
  const auto format = static_cast<WGPUTextureFormat>(cFormat);
  const auto aspect = static_cast<WGPUTextureAspect>(cAspect);
  const WGPUOrigin3D offsets = cOffsets;
  const WGPUExtent3D extents = cExtents;
  int bytesPerPixel = 0;
  switch (format)
  {
    case WGPUTextureFormat_RGBA8Unorm:
    case WGPUTextureFormat_BGRA8Unorm:
      bytesPerPixel = 4;
      break;
    case WGPUTextureFormat_RGBA32Uint:
      bytesPerPixel = 16;
      break;
    case WGPUTextureFormat_Depth24Plus:
      bytesPerPixel = 3;
      break;
    case WGPUTextureFormat_Depth24PlusStencil8:
      bytesPerPixel = 4;
      break;
    case WGPUTextureFormat_R32Uint:
      bytesPerPixel = 4;
      break;
    default:
      vtkErrorMacro(
        << "Unhandled texture format in vtkWebGPUTextureDeviceResource::GetBytesPerPixel: "
        << int(format));
      return;
  }

  // Bytes needs to be a multiple of 256
  vtkIdType bytesPerRow = vtkWebGPUConfiguration::Align(extents.width * bytesPerPixel, 256);

  // Creating the buffer that will hold the data of the texture
  WGPUBufferDescriptor bufferDescriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
  bufferDescriptor.label = WGPUStringView{ "Buffer descriptor for mapping texture", WGPU_STRLEN };
  bufferDescriptor.mappedAtCreation = false;
  bufferDescriptor.nextInChain = nullptr;
  bufferDescriptor.size = bytesPerRow * extents.height;
  bufferDescriptor.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;

  vtkWebGPU::Buffer buffer =
    vtkWebGPU::Buffer::Acquire(this->WGPUConfiguration->CreateBuffer(bufferDescriptor));

  // Parameters for copying the texture
  WGPUTexelCopyTextureInfo texelCopyTexture = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  texelCopyTexture.mipLevel = static_cast<uint32_t>(mipLevel);
  texelCopyTexture.origin = offsets;
  texelCopyTexture.texture = wgpuTexture;
  texelCopyTexture.aspect = aspect;

  // Parameters for copying the buffer
  unsigned int mipLevelWidth = std::floor(extents.width / std::pow(2, mipLevel));
  unsigned int mipLevelHeight = std::floor(extents.height / std::pow(2, mipLevel));
  WGPUTexelCopyBufferInfo texelCopyBuffer = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
  texelCopyBuffer.buffer = buffer;
  texelCopyBuffer.layout.offset = 0;
  texelCopyBuffer.layout.rowsPerImage = mipLevelHeight;
  texelCopyBuffer.layout.bytesPerRow = bytesPerRow;

  // Copying the texture to the buffer
  vtkWebGPU::CommandEncoder commandEncoder = vtkWebGPU::CommandEncoder::Acquire(
    wgpuDeviceCreateCommandEncoder(this->WGPUConfiguration->GetDevice(), nullptr));
  WGPUExtent3D copySize = { mipLevelWidth, mipLevelHeight, extents.depthOrArrayLayers };
  wgpuCommandEncoderCopyTextureToBuffer(
    commandEncoder, &texelCopyTexture, &texelCopyBuffer, &copySize);

  // Submitting the comand
  vtkWebGPU::CommandBuffer commandBuffer =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(commandEncoder, nullptr));
  vtkWebGPU::Queue queue =
    vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(this->WGPUConfiguration->GetDevice()));
  WGPUCommandBuffer rawCommandBuffer = commandBuffer;
  const bool accessed =
    wgpuTexture == this->ColorAttachment.Texture && this->BeginColorAttachmentAccess();
  wgpuQueueSubmit(queue, 1, &rawCommandBuffer);
  if (accessed)
  {
    this->EndColorAttachmentAccess();
  }

  auto bufferMapCallback =
    [](WGPUMapAsyncStatus status, WGPUStringView message, void* userdata1, void* /*userdata2*/)
  {
    auto* mapData = static_cast<InternalMapTextureAsyncData*>(userdata1);
    if (status == WGPUMapAsyncStatus_Success)
    {
      const void* mappedRange =
        wgpuBufferGetConstMappedRange(mapData->buffer.Get(), 0, mapData->byteSize);
      mapData->userCallback(mappedRange, mapData->bytesPerRow, mapData->userData);
      wgpuBufferUnmap(mapData->buffer.Get());
    }
    else
    {
      vtkLog(WARNING, << "Failed to map [Texture \'"
                      << (mapData->bufferLabel.empty() ? "(nolabel)" : mapData->bufferLabel)
                      << "\'] with error=" << static_cast<std::uint32_t>(status) << ". "
                      << vtkWebGPUStringViewToStdString(message));
    }
#if defined(__EMSCRIPTEN__)
    wgpuBufferRelease(mapData->buffer.Get());
#endif
    // Hand the reference over instead of dropping it here: the implementation is
    // still holding a lock on this buffer. See DeferBufferRelease.
    if (mapData->configuration != nullptr)
    {
      mapData->configuration->DeferBufferRelease(mapData->buffer.Release());
    }
    // Freeing the callbackData structure as it was dynamically allocated
    delete mapData;
  };

  // Now mapping the buffer that contains the texture data to the CPU
  // Dynamically allocating here because we callbackData to stay alive even after exiting this
  // function (because buffer.MapAsync is asynchronous). buffer.MapAsync() also takes a raw pointer
  // so we cannot use smart pointers here
  InternalMapTextureAsyncData* callbackData = new InternalMapTextureAsyncData();
  callbackData->buffer = buffer;
  callbackData->bufferLabel = this->GetObjectDescription() + " ReadTextureFromGPU map buffer";
  callbackData->byteSize = bufferDescriptor.size;
  callbackData->bytesPerRow = bytesPerRow;
  callbackData->userCallback = callback;
  callbackData->userData = userData;
  callbackData->configuration = this->WGPUConfiguration;
#if defined(__EMSCRIPTEN__)
  // keep buffer alive for map.
  // See https://issues.chromium.org/issues/399131918
  wgpuBufferAddRef(callbackData->buffer.Get());
#endif
  WGPUBufferMapCallbackInfo mapCallbackInfo = {};
  mapCallbackInfo.mode = WGPUCallbackMode_AllowProcessEvents;
  mapCallbackInfo.callback = bufferMapCallback;
  mapCallbackInfo.userdata1 = callbackData;
  wgpuBufferMapAsync(
    callbackData->buffer.Get(), WGPUMapMode_Read, 0, bufferDescriptor.size, mapCallbackInfo);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ReadTextureFromGPU(WGPUTexture& wgpuTexture, WGPUTextureFormat format,
  std::size_t mipLevel, WGPUTextureAspect aspect,
  vtkWebGPURenderWindow::TextureMapCallback callback, void* userData)
{
  WGPUTexture texture = wgpuTexture;
  WGPUOrigin3D origin{ 0, 0, 0 };
  WGPUExtent3D extents{ wgpuTextureGetWidth(texture), wgpuTextureGetHeight(texture),
    wgpuTextureGetDepthOrArrayLayers(texture) };
  this->ReadTextureFromGPU(
    wgpuTexture, format, mipLevel, aspect, origin, extents, callback, userData);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::RenderOffscreenTexture()
{
  vtkWebGPUCheckUnconfigured(this);
  if (this->Surface == nullptr)
  {
    vtkErrorMacro(<< "Cannot render offscreen texture because surface is null!");
    return;
  }
  WGPUSurfaceTexture surfaceTexture = WGPU_SURFACE_TEXTURE_INIT;
  wgpuSurfaceGetCurrentTexture(this->Surface, &surfaceTexture);
  // The surface hands back an owned reference each frame. Adopt it into the
  // member so it stays alive until Frame() has submitted and presented the work
  // that draws into it; a stale one from a frame that never reached Frame() is
  // dropped here.
  vtkWebGPU::ReleaseAndNull(this->SurfaceTexture, wgpuTextureRelease);
  this->SurfaceTexture = surfaceTexture.texture;

  // Early exit if surface did not give a texture
  if (surfaceTexture.texture == nullptr)
  {
    switch (surfaceTexture.status)
    {
      case WGPUSurfaceGetCurrentTextureStatus_Timeout:
      case WGPUSurfaceGetCurrentTextureStatus_Lost:
      case WGPUSurfaceGetCurrentTextureStatus_Error:
        vtkErrorMacro(<< "Cannot render offscreen texture because SurfaceGetCurrentTextureStatus="
                      << static_cast<int>(surfaceTexture.status));
        return;
      case WGPUSurfaceGetCurrentTextureStatus_Outdated:
        // Surface configuration is outdated, likely due to window resize
        vtkDebugMacro(<< "Surface texture is outdated, triggering reconfiguration");
        // Trigger a reconfiguration and re-render
        this->Modified();
        return;
      case WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal:
      {
        static bool warnOnce = false;
        if (!warnOnce)
        {
          vtkWarningMacro(<< "Surface texture format is suboptimal!");
          warnOnce = true;
        }
        break;
      }
      default:
        break;
    }
  }
  else
  {
    // Validate surface texture dimensions match expected size
    auto texWidth = wgpuTextureGetWidth(surfaceTexture.texture);
    auto texHeight = wgpuTextureGetHeight(surfaceTexture.texture);
    if (texWidth != static_cast<uint32_t>(this->SurfaceConfiguredSize[0]) ||
      texHeight != static_cast<uint32_t>(this->SurfaceConfiguredSize[1]))
    {
      vtkDebugMacro(<< "Surface texture size (" << texWidth << "x" << texHeight
                    << ") does not match configured size (" << this->SurfaceConfiguredSize[0] << "x"
                    << this->SurfaceConfiguredSize[1] << "). Surface needs reconfiguration.");
      // Surface size mismatch detected - this should trigger reconfiguration on next Start()
      // Skip this frame
      return;
    }
  }

  if (this->ColorCopyRenderPipeline.Slang != vtkWebGPUSlangInternals::GetGlobalRequest())
  {
    this->CreateColorCopyPipeline();
  }
  if (this->ColorAttachment.Texture == nullptr || this->ColorCopyRenderPipeline.Key.empty() ||
    this->ColorCopyRenderPipeline.BindGroup == nullptr || this->CommandEncoder == nullptr)
  {
    vtkErrorMacro(<< "Cannot render offscreen texture: missing required resources");
    return;
  }

  vtkWebGPU::TextureView surfaceView =
    vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(surfaceTexture.texture, nullptr));
  vtkWebGPURenderPassDescriptorInternals renderPassDescriptor({ surfaceView.Get() });
  renderPassDescriptor.label = WGPUStringView{ "Render offscreen texture", WGPU_STRLEN };
  renderPassDescriptor.ColorAttachments[0].clearValue = { 0.0, 0.0, 0.0, 1.0 };

  if (vtkWebGPU::RenderPassEncoder encoderHandle = vtkWebGPU::RenderPassEncoder::Acquire(
        this->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor))))
  {
    WGPURenderPassEncoder encoder = encoderHandle;
    wgpuRenderPassEncoderSetViewport(
      encoder, 0, 0, this->SurfaceConfiguredSize[0], this->SurfaceConfiguredSize[1], 0.0f, 1.0f);
    wgpuRenderPassEncoderSetScissorRect(
      encoder, 0, 0, this->SurfaceConfiguredSize[0], this->SurfaceConfiguredSize[1]);

    const auto pipeline =
      this->WGPUPipelineCache->GetRenderPipeline(this->ColorCopyRenderPipeline.Key);
    wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
    wgpuRenderPassEncoderSetBindGroup(
      encoder, 0, this->ColorCopyRenderPipeline.BindGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(encoder, 4, 1, 0, 0);
    wgpuRenderPassEncoderEnd(encoder);
  }
  else
  {
    vtkErrorMacro(<< "Failed to create render pass for offscreen texture");
    return;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::FlushCommandBuffers(vtkTypeUInt32 count, WGPUCommandBuffer* buffers)
{
  vtkDebugMacro(<< __func__ << "count=" << count);
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot flush command buffers because WebGPU device is not ready!");
    return;
  }
  if (count > 0 && buffers == nullptr)
  {
    vtkErrorMacro(<< "Cannot flush command buffers because buffers is null even though count ("
                  << count << ") > 0");
    return;
  }
  if (vtkWebGPU::Queue queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(device)))
  {
    wgpuQueueSubmit(queue, count, buffers);
  }
  else
  {
    vtkErrorMacro(<< "Cannot flush command buffers because this render window failed to obtain a "
                     "queue from device "
                  << device);
    return;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SetSize(int width, int height)
{
  if (this->InRender)
  {
    this->PendingSize[0] = width;
    this->PendingSize[1] = height;
    this->HasPendingSize = true;
    return;
  }
  this->HasPendingSize = false;
  this->Superclass::SetSize(width, height);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::Start()
{
  vtkDebugMacro(<< __func__ << '(' << this->Size[0] << ',' << this->Size[1] << ')');

  this->Size[0] = (this->Size[0] > 0 ? this->Size[0] : 300);
  this->Size[1] = (this->Size[1] > 0 ? this->Size[1] : 300);

  vtkDebugMacro(<< __func__ << " Initialized=" << this->Initialized);

  if (!this->Initialized)
  {
    this->Initialize();
  }
  if (this->WGPUUnavailable)
  {
    return;
  }

  if (this->RendersIntoSharedTexture() && !this->AttachedSharedTexture->IsAccessed() &&
    (this->AttachedSharedTexture->GetWidth() != this->Size[0] ||
      this->AttachedSharedTexture->GetHeight() != this->Size[1]))
  {
    vtkWarningMacro(<< "Detaching the shared texture: its size, "
                    << this->AttachedSharedTexture->GetWidth() << 'x'
                    << this->AttachedSharedTexture->GetHeight()
                    << ", is no longer that of the render window, " << this->Size[0] << 'x'
                    << this->Size[1] << '.');
    this->DetachSharedTexture();
  }

  if (this->Size[0] != this->SurfaceConfiguredSize[0] ||
    this->Size[1] != this->SurfaceConfiguredSize[1])
  {
    // Window's size changed, need to recreate the swap chain, textures, ...
    this->ReleaseStereoResources();
    this->DestroyColorCopyPipeline();
    this->DestroyDepthStencilAttachment();
    this->DestroyIdsAttachment();
    this->DestroyOffscreenColorAttachment();
    this->UnconfigureSurface();
    this->ConfigureSurface();
    this->CreateOffscreenColorAttachment();
    this->CreateDepthStencilAttachment();
    this->CreateIdsAttachment();
    if (this->Surface != nullptr)
    {
      this->CreateColorCopyPipeline();
    }
    this->RecreateComputeRenderTextures();
  }
  if (!this->RendersIntoSharedTexture() && this->AttachedSharedTexture != nullptr &&
    this->AttachedSharedTexture->IsAccessed())
  {
    // The frame started before was never finished, and this one is not shown.
    this->EndColorAttachmentAccess();
  }
  this->SelectColorAttachment();
  if (this->RendersIntoSharedTexture() && !this->AttachedSharedTexture->IsAccessed() &&
    !this->AttachedSharedTexture->BeginAccess(/*keepContents=*/false))
  {
    this->DetachSharedTexture();
  }

  this->CreateCommandEncoder();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SubmitCommandEncoder()
{
  if (this->CommandEncoder == nullptr)
  {
    return;
  }
  WGPUCommandBufferDescriptor cmdBufDesc = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
  // Keep the command buffer alive until it has been submitted.
  vtkWebGPU::CommandBuffer wrapper =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(this->CommandEncoder, &cmdBufDesc));
  WGPUCommandBuffer cmdBuffer = wrapper;
  vtkWebGPU::ReleaseAndNull(this->CommandEncoder, wgpuCommandEncoderRelease);
  this->FlushCommandBuffers(1, &cmdBuffer);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CompleteEye()
{
  if (this->WGPUUnavailable)
  {
    return;
  }
  this->SubmitCommandEncoder();
  this->PostRenderComputePipelines();
  // Surface LIC of what the renderers' hooks wrote (vtkWebGPUSurfaceLIC).
  {
    vtkRenderer* renderer;
    vtkCollectionSimpleIterator it;
    for (this->Renderers->InitTraversal(it); (renderer = this->Renderers->GetNextRenderer(it));)
    {
      auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
      if (wgpuRenderer && wgpuRenderer->GetSurfaceLIC())
      {
        wgpuRenderer->GetSurfaceLIC()->Execute(this, wgpuRenderer);
      }
    }
  }
  this->CreateCommandEncoder();
  this->PostRasterizationRender();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::Frame()
{
  if (this->WGPUUnavailable)
  {
    return;
  }
  vtkDebugMacro(<< __func__);
  vtkWebGPUCheckUnconfigured(this);
  this->Superclass::Frame();

  // Without Start() before it, a frame draws over the last image.
  this->BeginColorAttachmentAccess();
  if (!this->EyeCompleted)
  {
    this->CompleteEye();
  }

  // The full-screen-quad pass copies the offscreen attachment to the surface. Without a surface
  // the attachment is already the final image, and GetPixelData() reads it from there.
  const bool present = this->SwapBuffers && this->Surface != nullptr && this->PresentsToSurface();
  if (present)
  {
    this->RenderOffscreenTexture();
  }

  if (this->AttachedSharedTexture != nullptr && this->AttachedSharedTexture->IsAccessed())
  {
    this->AttachedSharedTexture->EncodeOpaque(this->CommandEncoder);
    this->SubmitCommandEncoder();
    this->EndColorAttachmentAccess();
    this->WaitForCompletion();
  }
  else
  {
    this->SubmitCommandEncoder();
    if (this->RendersIntoSharedTexture())
    {
      // The image was rendered with SwapBuffers off, and is shown now.
      this->AttachedSharedTexture->CopyFromRenderWindow();
    }
  }

  if (present)
  {
    // On web, html5 `requestAnimateFrame` takes care of presentation.
#ifndef __EMSCRIPTEN__
    wgpuSurfacePresent(this->Surface);
#endif
  }

  // The frame's work has been submitted, so the reference the surface handed out
  // in RenderOffscreenTexture() can go.
  vtkWebGPU::ReleaseAndNull(this->SurfaceTexture, wgpuTextureRelease);

  // Clean up staging buffer for SetPixelData.
  if (this->StagingPixelData.Buffer != nullptr)
  {
    wgpuBufferDestroy(this->StagingPixelData.Buffer);
    vtkWebGPU::ReleaseAndNull(this->StagingPixelData.Buffer, wgpuBufferRelease);
  }

  this->ReleaseRGBAPixelData(nullptr);

  // Geometry and resolve commands have been submitted. Read back only the small
  // diagnostics buffer, without waiting for it on the interactive render path.
  // For two-eye stereo, these statistics describe only the right eye.
  for (auto renderer : vtk::Range(this->Renderers))
  {
    if (auto* webgpu = vtkWebGPURenderer::SafeDownCast(renderer); webgpu && webgpu->GetDraw())
    {
      webgpu->UpdateDeepFramebufferStatistics();
    }
  }

#ifndef NDEBUG
  // This lets the implementation execute all callbacks so that validation errors are output in
  // the console.
  this->WGPUConfiguration->ProcessEvents();
#endif
  this->EyeCompleted = false;

  this->InvokeEvent(vtkCommand::WindowFrameEvent, nullptr);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::End()
{
  vtkDebugMacro(<< __func__);
  vtkWebGPUCheckUnconfigured(this);

  // If user called SetPixelData or it's variant, source our offscreen texture from that data.
  if (this->StagingPixelData.Buffer != nullptr)
  {
    if (this->CommandEncoder == nullptr)
    {
      vtkErrorMacro(<< "Cannot copy staging RGBA pixel buffer provided by SetPixelData into "
                       "texture because the command encoder is null!");
      return;
    }
    // copy data to texture.
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = this->ColorAttachment.Texture;
    destination.mipLevel = 0;
    destination.origin = *reinterpret_cast<const WGPUOrigin3D*>(&this->StagingPixelData.Origin);
    destination.aspect = WGPUTextureAspect_All;

    WGPUTexelCopyBufferInfo source = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    source.buffer = this->StagingPixelData.Buffer;
    source.layout =
      *reinterpret_cast<const WGPUTexelCopyBufferLayout*>(&this->StagingPixelData.Layout);
    this->Start();
    vtkScopedEncoderDebugGroup(this->CommandEncoder, "Copy staging RGBA pixel buffer to texture");
    wgpuCommandEncoderCopyBufferToTexture(
      this->CommandEncoder, &source, &destination, &this->StagingPixelData.Extent);
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::IsCompositedStereo()
{
  if (!this->StereoRender)
  {
    return false;
  }
  switch (this->StereoType)
  {
    case VTK_STEREO_RED_BLUE:
    case VTK_STEREO_ANAGLYPH:
    case VTK_STEREO_INTERLACED:
    case VTK_STEREO_DRESDEN:
    case VTK_STEREO_CHECKERBOARD:
    case VTK_STEREO_SPLITVIEWPORT_HORIZONTAL:
      return true;
    default:
      return false;
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::EnsureStereoResources()
{
  if (this->StereoCompositing.Eyes[0].Texture)
  {
    return true;
  }
  auto failed = [&]()
  {
    if (!this->StereoCompositing.FailureReported)
    {
      this->StereoCompositing.FailureReported = true;
      vtkErrorMacro(<< "Failed to create stereo compositing resources; the right "
                       "eye is shown. Retrying on subsequent frames.");
    }
    this->ReleaseStereoResources();
    return false;
  };
  const auto device = this->GetDevice();
  if (!device)
  {
    return failed();
  }
  for (int eye = 0; eye < 2; ++eye)
  {
    auto& attachment = this->StereoCompositing.Eyes[eye];
    const std::string label =
      std::string(eye == 0 ? "StereoEyeLeft-" : "StereoEyeRight-") + this->GetObjectDescription();
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = vtkWebGPUMakeStringView(label);
    descriptor.size = { static_cast<uint32_t>(this->SurfaceConfiguredSize[0]),
      static_cast<uint32_t>(this->SurfaceConfiguredSize[1]), 1 };
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.format = this->ColorAttachment.Format;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    attachment.Texture = this->WGPUConfiguration->CreateTexture(descriptor);
    if (!attachment.Texture)
    {
      return failed();
    }
    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2D;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.arrayLayerCount = 1;
    attachment.View = this->WGPUConfiguration->CreateView(attachment.Texture, viewDescriptor);
    attachment.Format = descriptor.format;
    if (!attachment.View)
    {
      return failed();
    }
  }

  const std::string label = "StereoCompositor-" + this->GetObjectDescription();
  this->StereoCompositing.OptionsBuffer = this->WGPUConfiguration->CreateBuffer(
    sizeof(StereoOptions), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, label.c_str());
  if (!this->StereoCompositing.OptionsBuffer)
  {
    return failed();
  }
  vtkWebGPU::BindGroupLayout layout = vtkWebGPU::BindGroupLayout::Acquire(
    vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
      { { 0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform, false,
          sizeof(StereoOptions) },
        { 1, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D },
        { 2, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D } },
      label));
  if (!layout)
  {
    return failed();
  }
  WGPUBindGroupLayout rawLayout = layout;
  vtkWebGPU::PipelineLayout pipelineLayout = vtkWebGPU::PipelineLayout::Acquire(
    vtkWebGPUPipelineLayoutInternals::MakeBasicPipelineLayout(device, &rawLayout));
  if (!pipelineLayout)
  {
    return failed();
  }
  this->StereoCompositing.BindGroup = vtkWebGPUBindGroupInternals::MakeBindGroup(device, layout,
    { { 0, this->StereoCompositing.OptionsBuffer, 0, sizeof(StereoOptions) },
      { 1, this->StereoCompositing.Eyes[0].View }, { 2, this->StereoCompositing.Eyes[1].View } },
    label);
  if (!this->StereoCompositing.BindGroup)
  {
    return failed();
  }

  vtkWebGPURenderPipelineDescriptorInternals descriptor;
  descriptor.label = vtkWebGPUMakeStringView(label);
  descriptor.layout = pipelineLayout;
  descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  descriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  descriptor.cTargets[0].format = this->GetOffscreenColorTextureFormat();
  descriptor.cTargets[0].blend = nullptr;
  descriptor.DisableDepthStencil();
  descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;
  this->StereoCompositing.Key =
    this->WGPUPipelineCache->GetPipelineKey(&descriptor, ::StereoCompositor);
  this->WGPUPipelineCache->CreateRenderPipeline(&descriptor, this, ::StereoCompositor);
  if (!this->WGPUPipelineCache->GetRenderPipeline(this->StereoCompositing.Key))
  {
    return failed();
  }
  this->StereoCompositing.WrittenMode = -1;
  this->StereoCompositing.FailureReported = false;
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ReleaseStereoResources()
{
  vtkWebGPU::ReleaseAndNull(this->StereoCompositing.BindGroup, wgpuBindGroupRelease);
  for (auto& eye : this->StereoCompositing.Eyes)
  {
    vtkWebGPU::ReleaseAndNull(eye.View, wgpuTextureViewRelease);
    vtkWebGPU::ReleaseAndNull(eye.Texture, wgpuTextureRelease);
  }
  vtkWebGPU::ReleaseAndNull(this->StereoCompositing.OptionsBuffer, wgpuBufferRelease);
  this->WGPUPipelineCache->DestroyRenderPipeline(this->StereoCompositing.Key);
  this->StereoCompositing.Key.clear();
  this->StereoCompositing.WrittenMode = -1;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SnapshotEye(int eye)
{
  vtkScopedEncoderDebugGroup(this->CommandEncoder, "Snapshot stereo eye");
  WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  source.texture = this->ColorAttachment.Texture;
  WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  destination.texture = this->StereoCompositing.Eyes[eye].Texture;
  WGPUExtent3D extent = WGPU_EXTENT_3D_INIT;
  extent.width = this->SurfaceConfiguredSize[0];
  extent.height = this->SurfaceConfiguredSize[1];
  extent.depthOrArrayLayers = 1;
  wgpuCommandEncoderCopyTextureToTexture(this->CommandEncoder, &source, &destination, &extent);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ComposeStereo()
{
  auto& resources = this->StereoCompositing;
  if (resources.WrittenMode != this->StereoType ||
    resources.WrittenMask[0] != this->AnaglyphColorMask[0] ||
    resources.WrittenMask[1] != this->AnaglyphColorMask[1] ||
    resources.WrittenSaturation != this->AnaglyphColorSaturation)
  {
    StereoOptions options{};
    options.Mode = this->StereoType;
    options.LeftMask = this->AnaglyphColorMask[0];
    options.RightMask = this->AnaglyphColorMask[1];
    const float a = this->AnaglyphColorSaturation;
    for (int x = 0; x < 256; ++x)
    {
      options.Anaglyph[x][0] = static_cast<std::uint32_t>(int((1.0 - a) * x * 0.3086));
      options.Anaglyph[x][1] = static_cast<std::uint32_t>(int((1.0 - a) * x * 0.6094));
      options.Anaglyph[x][2] = static_cast<std::uint32_t>(int((1.0 - a) * x * 0.0820));
      options.Anaglyph[x][3] = static_cast<std::uint32_t>(int(a * x));
    }
    this->WGPUConfiguration->WriteBuffer(
      resources.OptionsBuffer, 0, &options, sizeof(options), "StereoOptions");
    resources.WrittenMode = this->StereoType;
    resources.WrittenMask[0] = this->AnaglyphColorMask[0];
    resources.WrittenMask[1] = this->AnaglyphColorMask[1];
    resources.WrittenSaturation = this->AnaglyphColorSaturation;
  }

  vtkWebGPURenderPassDescriptorInternals descriptor({ this->ColorAttachment.View });
  descriptor.label = WGPUStringView{ "Stereo composition", WGPU_STRLEN };
  descriptor.ColorAttachments[0].clearValue = { 0.0, 0.0, 0.0, 1.0 };
  vtkWebGPU::RenderPassEncoder pass =
    vtkWebGPU::RenderPassEncoder::Acquire(this->NewRenderPass(descriptor));
  if (!pass)
  {
    vtkErrorMacro(<< "Failed to create the stereo composition render pass.");
    return;
  }
  wgpuRenderPassEncoderSetViewport(
    pass, 0, 0, this->SurfaceConfiguredSize[0], this->SurfaceConfiguredSize[1], 0.0f, 1.0f);
  wgpuRenderPassEncoderSetScissorRect(
    pass, 0, 0, this->SurfaceConfiguredSize[0], this->SurfaceConfiguredSize[1]);
  wgpuRenderPassEncoderSetPipeline(pass, this->WGPUPipelineCache->GetRenderPipeline(resources.Key));
  wgpuRenderPassEncoderSetBindGroup(pass, 0, resources.BindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(pass, 4, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::StereoUpdate()
{
  this->EyeCompleted = false;
  this->Superclass::StereoUpdate();
  if (this->IsCompositedStereo())
  {
    this->EnsureStereoResources();
  }
  else
  {
    this->ReleaseStereoResources();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::StereoMidpoint()
{
  if (this->StereoType == VTK_STEREO_CRYSTAL_EYES && !this->WarnedCrystalEyes)
  {
    vtkWarningMacro(
      << "Quad-buffer stereo is not supported by the WebGPU backend; the right eye is shown.");
    this->WarnedCrystalEyes = true;
  }
  const bool twoEyes = this->StereoType != VTK_STEREO_LEFT && this->StereoType != VTK_STEREO_RIGHT;
  if (twoEyes)
  {
    this->CompleteEye();
  }
  for (auto renderer : vtk::Range(this->Renderers))
  {
    renderer->StereoMidpoint();
  }
  if (twoEyes)
  {
    if (this->StereoCompositing.Eyes[0].Texture)
    {
      this->SnapshotEye(0);
    }
    // Submit the left eye's remaining commands before right-eye preparation can enqueue
    // WriteBuffer updates to shared uniforms. Encoding commands does not order them ahead
    // of queue writes; submission establishes that order without waiting for GPU completion.
    this->SubmitCommandEncoder();
    this->CreateCommandEncoder();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::StereoRenderComplete()
{
  if (this->WGPUUnavailable)
  {
    return;
  }
  if (!this->IsCompositedStereo() || this->StereoCompositing.Eyes[0].Texture == nullptr)
  {
    return;
  }
  // Composited frames complete post-render compute and post-raster props before End() and
  // RenderEvent. Mono and non-composited stereo complete them later, inside Frame().
  this->CompleteEye();
  this->SnapshotEye(1);
  this->ComposeStereo();
  // Submit before End() and RenderEvent so staged SetPixelData or an observer cannot discard
  // the composition, and a RenderEvent readback sees the result.
  this->SubmitCommandEncoder();
  this->CreateCommandEncoder();
  this->EyeCompleted = true;
}

//------------------------------------------------------------------------------
const char* vtkWebGPURenderWindow::GetRenderingBackend()
{
  return "WebGPU";
}

//------------------------------------------------------------------------------
void* vtkWebGPURenderWindow::GetGenericContext()
{
  return static_cast<void*>(this->WGPUConfiguration->GetDevice());
}

//------------------------------------------------------------------------------
unsigned char* vtkWebGPURenderWindow::GetPixelData(
  int x1, int y1, int x2, int y2, int front, int right)
{
  (void)front;
  (void)right;
  const auto componentMapping = this->GetComponentMapping(this->ColorAttachment.Format, 3);
  using TInput = unsigned char;
  using TOutput = unsigned char;
  // Copied unchanged: the fast path.
  std::function<TOutput(TInput)> converter;
  return this->GetTextureDataInternal<TOutput, TInput>(this->ColorAttachment.Texture,
    this->ColorAttachment.Format, x1, y1, x2, y2, componentMapping, converter);
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetPixelData(
  int x1, int y1, int x2, int y2, int front, vtkUnsignedCharArray* data, int right)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;

  const int numberOfComponents = 3;
  data->SetNumberOfComponents(numberOfComponents);
  unsigned char* pixels = this->GetPixelData(xMin, yMin, xMax, yMax, front, right);
  // take ownership of pixels
  data->SetArray(
    pixels, width * height * numberOfComponents, 0, vtkAbstractArray::VTK_DATA_ARRAY_DELETE);
  return data->GetNumberOfValues();
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetPixelData(
  int x, int y, int x2, int y2, unsigned char* data, int front, int right)
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, 0);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot set pixel data because WebGPU device is not ready!");
    return 0;
  }
  (void)front;
  (void)right;
  const int nComp = 3;
  int yOffset = this->Size[1] - y2 - 1;
  int width = (x2 - x) + 1;
  int height = (y2 - y) + 1;
  int bytesPerRow = static_cast<int>(vtkWebGPUConfiguration::Align(width * nComp, 256));
  int size = bytesPerRow * height;

  const std::string label = "StagingRGBPixelData-" + this->GetObjectDescription();
  WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
  desc.mappedAtCreation = true;
  desc.label = vtkWebGPUMakeStringView(label);
  desc.size = size;
  desc.usage = WGPUBufferUsage_CopySrc;

  vtkWebGPU::ReleaseAndNull(this->StagingPixelData.Buffer, wgpuBufferRelease);
  this->StagingPixelData.Buffer = this->WGPUConfiguration->CreateBuffer(desc);
  if (this->StagingPixelData.Buffer == nullptr)
  {
    vtkErrorMacro(<< "Failed to create buffer for staging pixel data using device " << device);
    return 0;
  }
  auto mapped = reinterpret_cast<unsigned char*>(
    wgpuBufferGetMappedRange(this->StagingPixelData.Buffer, 0, size));
  if (mapped == nullptr)
  {
    vtkErrorMacro(<< "Failed to map staging pixel data!");
    return 0;
  }
  unsigned long dstIdx = 0;
  const unsigned long nPad = bytesPerRow - width * nComp;
  int componentMap[3] = {};
  if (this->ColorAttachment.Format == WGPUTextureFormat_BGRA8Unorm)
  {
    componentMap[0] = 2;
    componentMap[1] = 1;
    componentMap[2] = 0;
  }
  else if (this->ColorAttachment.Format == WGPUTextureFormat_RGBA8Unorm)
  {
    componentMap[0] = 0;
    componentMap[1] = 1;
    componentMap[2] = 2;
  }
  for (int j = height - 1; j > -1; --j)
  {
    for (int i = 0; i < width; ++i)
    {
      int srcIdx = i + j * bytesPerRow;
      for (const auto& comp : componentMap)
      {
        mapped[dstIdx + comp] = data[srcIdx++];
      }
      mapped[dstIdx + nComp] = 255;
      dstIdx += nComp;
    }
    dstIdx += nPad;
  }

  this->StagingPixelData.Layout.bytesPerRow = bytesPerRow;
  this->StagingPixelData.Layout.offset = 0;
  this->StagingPixelData.Layout.rowsPerImage = height;

  this->StagingPixelData.Extent.width = width;
  this->StagingPixelData.Extent.height = height;
  this->StagingPixelData.Extent.depthOrArrayLayers = 1;

  this->StagingPixelData.Origin.x = x;
  this->StagingPixelData.Origin.y = yOffset;
  this->StagingPixelData.Origin.z = 0;

  return size;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetPixelData(
  int x, int y, int x2, int y2, vtkUnsignedCharArray* data, int front, int right)
{
  return this->SetPixelData(x, y, x2, y2, data->GetPointer(0), front, right);
}

//------------------------------------------------------------------------------
float* vtkWebGPURenderWindow::GetRGBAPixelData(
  int x1, int y1, int x2, int y2, int front, int right /*=0*/)
{
  (void)front;
  (void)right;
  const auto componentMapping = this->GetComponentMapping(this->ColorAttachment.Format, 4);
  using TInput = unsigned char;
  using TOutput = float;
  auto converter = [](TInput val) -> TOutput { return val / 255.0f; };
  return this->GetTextureDataInternal<TOutput, TInput>(this->ColorAttachment.Texture,
    this->ColorAttachment.Format, x1, y1, x2, y2, componentMapping, converter);
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetRGBAPixelData(
  int x1, int y1, int x2, int y2, int front, vtkFloatArray* data, int right /*=0*/)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;
  const int numberOfComponents = 4;
  data->SetNumberOfComponents(numberOfComponents);
  float* pixels = this->GetRGBAPixelData(xMin, yMin, xMax, yMax, front, right);
  // take ownership of pixels
  data->SetArray(
    pixels, width * height * numberOfComponents, 0, vtkAbstractArray::VTK_DATA_ARRAY_DELETE);
  return data->GetNumberOfValues();
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetRGBAPixelData(
  int x, int y, int x2, int y2, float* data, int front, int blend /*=0*/, int right /*=0*/)
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, 0);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot set RGBA pixel data because WebGPU device is not ready!");
    return 0;
  }
  (void)front;
  (void)blend;
  (void)right;
  const int nComp = 4;
  int yOffset = this->Size[1] - y2 - 1;
  int width = (x2 - x) + 1;
  int height = (y2 - y) + 1;
  int bytesPerRow = static_cast<int>(vtkWebGPUConfiguration::Align(width * nComp, 256));
  int size = bytesPerRow * height;

  const std::string label = "StagingRGBAPixelData-" + this->GetObjectDescription();
  WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
  desc.mappedAtCreation = true;
  desc.label = vtkWebGPUMakeStringView(label);
  desc.size = size;
  desc.usage = WGPUBufferUsage_CopySrc;

  vtkWebGPU::ReleaseAndNull(this->StagingPixelData.Buffer, wgpuBufferRelease);
  this->StagingPixelData.Buffer = this->WGPUConfiguration->CreateBuffer(desc);
  if (this->StagingPixelData.Buffer == nullptr)
  {
    vtkErrorMacro(<< "Failed to create buffer for staging pixel data using device " << device);
    return 0;
  }
  auto mapped = reinterpret_cast<unsigned char*>(
    wgpuBufferGetMappedRange(this->StagingPixelData.Buffer, 0, size));
  if (mapped == nullptr)
  {
    vtkErrorMacro(<< "Failed to map staging pixel data!");
    return 0;
  }
  unsigned long dstIdx = 0;
  const unsigned long nPad = bytesPerRow - width * nComp;
  int componentMap[4] = {};
  if (this->ColorAttachment.Format == WGPUTextureFormat_BGRA8Unorm)
  {
    componentMap[0] = 2;
    componentMap[1] = 1;
    componentMap[2] = 0;
    componentMap[3] = 3;
  }
  else if (this->ColorAttachment.Format == WGPUTextureFormat_RGBA8Unorm)
  {
    componentMap[0] = 0;
    componentMap[1] = 1;
    componentMap[2] = 2;
    componentMap[3] = 3;
  }
  for (int j = height - 1; j > -1; --j)
  {
    for (int i = 0; i < width; ++i)
    {
      int srcIdx = i + j * bytesPerRow;
      for (const auto& comp : componentMap)
      {
        mapped[dstIdx + comp] = static_cast<unsigned char>(data[srcIdx++] * 255.0);
      }
      dstIdx += nComp;
    }
    dstIdx += nPad;
  }
  wgpuBufferUnmap(this->StagingPixelData.Buffer);

  this->StagingPixelData.Layout.bytesPerRow = bytesPerRow;
  this->StagingPixelData.Layout.offset = 0;
  this->StagingPixelData.Layout.rowsPerImage = height;

  this->StagingPixelData.Extent.width = width;
  this->StagingPixelData.Extent.height = height;
  this->StagingPixelData.Extent.depthOrArrayLayers = 1;

  this->StagingPixelData.Origin.x = x;
  this->StagingPixelData.Origin.y = yOffset;
  this->StagingPixelData.Origin.z = 0;

  this->Start();
  this->End();
  this->Frame();
  return size;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetRGBAPixelData(
  int x, int y, int x2, int y2, vtkFloatArray* data, int front, int blend /*=0*/, int right /*=0*/)
{
  return this->SetRGBAPixelData(x, y, x2, y2, data->GetPointer(0), front, blend, right);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ReleaseRGBAPixelData(float* data)
{
  delete[] data;
}

unsigned char* vtkWebGPURenderWindow::GetRGBACharPixelData(
  int x1, int y1, int x2, int y2, int front, int right /*=0*/)
{
  (void)front;
  (void)right;
  const auto componentMapping = this->GetComponentMapping(this->ColorAttachment.Format, 4);
  using TInput = unsigned char;
  using TOutput = unsigned char;
  // Copied unchanged: the fast path.
  std::function<TOutput(TInput)> converter;
  return this->GetTextureDataInternal<TOutput, TInput>(this->ColorAttachment.Texture,
    this->ColorAttachment.Format, x1, y1, x2, y2, componentMapping, converter);
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetRGBACharPixelData(
  int x1, int y1, int x2, int y2, int front, vtkUnsignedCharArray* data, int right /*=0*/)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;
  const int numberOfComponents = 4;
  data->SetNumberOfComponents(numberOfComponents);
  unsigned char* pixels = this->GetRGBACharPixelData(xMin, yMin, xMax, yMax, front, right);
  // take ownership of pixels
  data->SetArray(
    pixels, width * height * numberOfComponents, 0, vtkAbstractArray::VTK_DATA_ARRAY_DELETE);
  return data->GetNumberOfValues();
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetRGBACharPixelData(
  int x, int y, int x2, int y2, unsigned char* data, int front, int blend /*=0*/, int right /*=0*/)
{
  vtkWebGPUCheckUnconfiguredWithReturn(this, 0);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot set RGBA char pixel data because WebGPU device is not ready!");
    return 0;
  }
  (void)front;
  (void)blend;
  (void)right;
  const int nComp = 4;
  int yOffset = this->Size[1] - y2 - 1;
  int width = (x2 - x) + 1;
  int height = (y2 - y) + 1;
  int bytesPerRow = static_cast<int>(vtkWebGPUConfiguration::Align(width * nComp, 256));
  int size = bytesPerRow * height;

  const std::string label = "StagingRGBACharPixelData-" + this->GetObjectDescription();
  WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
  desc.mappedAtCreation = true;
  desc.label = vtkWebGPUMakeStringView(label);
  desc.size = size;
  desc.usage = WGPUBufferUsage_CopySrc;

  vtkWebGPU::ReleaseAndNull(this->StagingPixelData.Buffer, wgpuBufferRelease);
  this->StagingPixelData.Buffer = this->WGPUConfiguration->CreateBuffer(desc);
  if (this->StagingPixelData.Buffer == nullptr)
  {
    vtkErrorMacro(<< "Failed to create buffer for staging pixel data using device " << device);
    return 0;
  }
  auto* mapped = reinterpret_cast<unsigned char*>(
    wgpuBufferGetMappedRange(this->StagingPixelData.Buffer, 0, size));
  if (mapped == nullptr)
  {
    vtkErrorMacro(<< "Failed to map staging pixel data!");
    return 0;
  }
  unsigned long dstIdx = 0;
  const unsigned long nPad = bytesPerRow - width * nComp;
  int componentMap[4] = {};
  if (this->ColorAttachment.Format == WGPUTextureFormat_BGRA8Unorm)
  {
    componentMap[0] = 2;
    componentMap[1] = 1;
    componentMap[2] = 0;
    componentMap[3] = 3;
  }
  else if (this->ColorAttachment.Format == WGPUTextureFormat_RGBA8Unorm)
  {
    componentMap[0] = 0;
    componentMap[1] = 1;
    componentMap[2] = 2;
    componentMap[3] = 3;
  }
  else
  {
    // TODO: Handle other formats.
    vtkErrorMacro(<< "Unsupported offscreen texture format!");
  }
  for (int j = height - 1; j > -1; --j)
  {
    for (int i = 0; i < width; ++i)
    {
      int srcIdx = (i + j * width) * nComp;
      for (const auto& comp : componentMap)
      {
        mapped[dstIdx + comp] = data[srcIdx++];
      }
      dstIdx += nComp;
    }
    dstIdx += nPad;
  }
  wgpuBufferUnmap(this->StagingPixelData.Buffer);

  this->StagingPixelData.Layout.bytesPerRow = bytesPerRow;
  this->StagingPixelData.Layout.offset = 0;
  this->StagingPixelData.Layout.rowsPerImage = height;

  this->StagingPixelData.Extent.width = width;
  this->StagingPixelData.Extent.height = height;
  this->StagingPixelData.Extent.depthOrArrayLayers = 1;

  this->StagingPixelData.Origin.x = x;
  this->StagingPixelData.Origin.y = yOffset;
  this->StagingPixelData.Origin.z = 0;

  this->Start();
  this->End();
  this->Frame();
  return size;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetRGBACharPixelData(int x, int y, int x2, int y2,
  vtkUnsignedCharArray* data, int front, int blend /*=0*/, int right /*=0*/)
{
  return this->SetRGBACharPixelData(x, y, x2, y2, data->GetPointer(0), front, blend, right);
}

//------------------------------------------------------------------------------
float* vtkWebGPURenderWindow::GetZbufferData(int x1, int y1, int x2, int y2)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;
  float* zValues = new float[width * height];
  this->GetZbufferData(xMin, yMin, xMax, yMax, zValues);
  return zValues;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetZbufferData(int x1, int y1, int x2, int y2, float* zValues)
{
  // Create a compute pipeline
  if (this->DepthCopyPipeline == nullptr)
  {
    this->DepthCopyPipeline = vtk::TakeSmartPointer(vtkWebGPUComputePipeline::New());
    this->DepthCopyPipeline->SetLabel("DepthCopy-" + this->GetObjectDescription());
    this->DepthCopyPipeline->SetWGPUConfiguration(this->WGPUConfiguration);
  }
  unsigned int textureWidth = 0;
  unsigned int textureHeight = 0;

  // Create a compute pass which copies the depth texture values into a vtkWebGPU::Buffer
  if (this->DepthCopyPass == nullptr)
  {
    this->DepthCopyPass = this->DepthCopyPipeline->CreateComputePass();
    this->DepthCopyPass->SetLabel("DepthCopy-" + this->GetObjectDescription());
    vtkSmartPointer<vtkWebGPUComputeRenderTexture> depthTexture;
    depthTexture = this->AcquireDepthBufferRenderTexture();
    textureWidth = depthTexture->GetWidth();
    textureHeight = depthTexture->GetHeight();

    depthTexture->SetLabel("DepthCopy-" + this->GetObjectDescription());
    this->DepthCopyPass->SetShaderEntryPoint("computeMain");
    this->DepthCopyTextureIndex = this->DepthCopyPass->AddRenderTexture(depthTexture);

    auto depthTextureView = this->DepthCopyPass->CreateTextureView(this->DepthCopyTextureIndex);
    depthTextureView->SetGroup(0);
    depthTextureView->SetBinding(0);
    depthTextureView->SetLabel("DepthCopy-" + this->GetObjectDescription());
    depthTextureView->SetMode(vtkWebGPUTextureView::TextureViewMode::READ_ONLY);
    depthTextureView->SetAspect(vtkWebGPUTextureView::TextureViewAspect::ASPECT_DEPTH);
    depthTextureView->SetFormat(vtkWebGPUTextureDeviceResource::TextureFormat::DEPTH_24_PLUS);
    this->DepthCopyPass->AddTextureView(depthTextureView);

    vtkNew<vtkWebGPUComputeBuffer> buffer;
    buffer->SetGroup(0);
    buffer->SetBinding(1);
    buffer->SetLabel("DepthCopy-" + this->GetObjectDescription());
    buffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
    buffer->SetByteSize(
      depthTexture->GetBytesPerPixel() * textureWidth * depthTexture->GetHeight());

    this->DepthCopyBufferIndex = this->DepthCopyPass->AddBuffer(buffer);
  }
  else
  {
    // Resize depth buffer if needed.
    auto depthTexture = this->DepthCopyPass->GetComputeTexture(this->DepthCopyTextureIndex);
    textureWidth = depthTexture->GetWidth();
    textureHeight = depthTexture->GetHeight();

    const auto byteSize =
      depthTexture->GetBytesPerPixel() * textureWidth * depthTexture->GetHeight();
    if (this->DepthCopyPass->GetBufferByteSize(this->DepthCopyBufferIndex) != byteSize)
    {
      this->DepthCopyPass->ResizeBuffer(this->DepthCopyBufferIndex, byteSize);
    }
  }

  this->DepthCopyPass->SetShaderSource(vtkWebGPUSlangInternals::GetPassSource(this,
    GetDepthCopyProgram(), {}, CopyDepthTextureToBuffer,
    vtkWebGPUSlangInternals::GetGlobalRequest(), this->SlangDepthCopyError, "DepthCopy"));

  int nbGroupsX = std::ceil(this->SurfaceConfiguredSize[0] / 8.0f);
  int nbGroupsY = std::ceil(this->SurfaceConfiguredSize[1] / 8.0f);
  this->DepthCopyPass->SetWorkgroups(nbGroupsX, nbGroupsY, 1);

  this->DepthCopyPass->Dispatch();

  struct CallbackData
  {
    float* outputValues;
    int xMin;
    int xMax;
    int yMin;
    int yMax;
    unsigned int width;
    unsigned int height;
  };
  auto onBufferMapped = [](const void* mappedData, void* userData)
  {
    CallbackData* callbackDataPtr = reinterpret_cast<CallbackData*>(userData);
    float* outputValues = callbackDataPtr->outputValues;
    const float* mappedDataAsF32 = reinterpret_cast<const float*>(mappedData);
    vtkIdType dstIdx = 0;
    for (int y = callbackDataPtr->yMax; y >= callbackDataPtr->yMin; y--)
    {
      for (int x = callbackDataPtr->xMin; x <= callbackDataPtr->xMax; x++)
      {
        // Callers pass the viewport size rather than its last index, so the
        // requested rectangle can run one row or column past the texture (and
        // FlipY() then wraps to -1). Clamp to keep the reads inside the map.
        const int xClamped = std::min(std::max(x, 0), static_cast<int>(callbackDataPtr->width) - 1);
        const int yClamped =
          std::min(std::max(y, 0), static_cast<int>(callbackDataPtr->height) - 1);
        const int mappedIndex = xClamped + yClamped * callbackDataPtr->width;
        outputValues[dstIdx++] = mappedDataAsF32[mappedIndex];
      }
    }
  };
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  CallbackData callbackData;
  callbackData.xMin = xMin;
  callbackData.xMax = xMax;
  callbackData.yMin = this->FlipY(yMax);
  callbackData.yMax = this->FlipY(yMin);
  callbackData.outputValues = zValues;
  callbackData.width = textureWidth;
  callbackData.height = textureHeight;
  this->DepthCopyPass->ReadBufferFromGPU(this->DepthCopyBufferIndex, onBufferMapped, &callbackData);
  this->DepthCopyPipeline->Update();
  return VTK_OK;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetZbufferData(int x1, int y1, int x2, int y2, vtkFloatArray* buffer)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;
  buffer->SetNumberOfComponents(1);
  buffer->SetNumberOfTuples(width * height);
  return this->GetZbufferData(xMin, yMin, xMax, yMax, buffer->GetPointer(0));
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetZbufferData(int, int, int, int, float*)
{
  return 0;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SetZbufferData(int, int, int, int, vtkFloatArray*)
{
  return 0;
}

//------------------------------------------------------------------------------
vtkTypeUInt32* vtkWebGPURenderWindow::GetIdsData(int x1, int y1, int x2, int y2)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  const auto componentMapping = this->GetComponentMapping(this->IdsAttachment.Format, 4);
  using TInput = uint32_t;
  using TOutput = vtkTypeUInt32;
  // Copied unchanged: the fast path.
  std::function<TOutput(TInput)> converter;
  return this->GetTextureDataInternal<TOutput, TInput>(this->IdsAttachment.Texture,
    this->IdsAttachment.Format, xMin, yMin, xMax, yMax, componentMapping, converter);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::GetIdsData(int x1, int y1, int x2, int y2, vtkTypeUInt32Array* data)
{
  int xMin = std::min(x1, x2);
  int xMax = std::max(x1, x2);
  int yMin = std::min(y1, y2);
  int yMax = std::max(y1, y2);
  int width = xMax - xMin + 1;
  int height = yMax - yMin + 1;
  const int outNumberOfComponents = 4;
  data->SetNumberOfComponents(outNumberOfComponents);
  data->SetComponentName(0, "CellId");
  data->SetComponentName(1, "PropId");
  data->SetComponentName(2, "CompositeId");
  data->SetComponentName(3, "ProcessId");
  auto* ids = this->GetIdsData(xMin, yMin, xMax, yMax);
  // take ownership of ids, which GetTextureDataInternal() allocated with new[]
  data->SetArray(ids, width * height * outNumberOfComponents, /*save=*/0,
    vtkAbstractArray::VTK_DATA_ARRAY_DELETE);
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::GetColorBufferSizes(int* rgba)
{
  rgba[0] = 8;
  rgba[1] = 8;
  rgba[2] = 8;
  rgba[3] = 8;
  return 32;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::WaitForCompletion()
{
  vtkWebGPUCheckUnconfigured(this);
  auto device = this->WGPUConfiguration->GetDevice();
  if (device == nullptr)
  {
    vtkErrorMacro(<< "Cannot wait for completion because WebGPU device is not ready!");
    return;
  }
  if (vtkWebGPU::Queue queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(device)))
  {
    WGPUQueueWorkDoneStatus workStatus = WGPUQueueWorkDoneStatus_Error;
    bool done = false;
    struct WorkDoneData
    {
      WGPUQueueWorkDoneStatus* status;
      bool* done;
    } workDoneData{ &workStatus, &done };
    WGPUQueueWorkDoneCallbackInfo workDoneCallbackInfo = {};
    workDoneCallbackInfo.mode = WGPUCallbackMode_AllowProcessEvents;
    workDoneCallbackInfo.callback =
      [](WGPUQueueWorkDoneStatus status, WGPUStringView, void* userdata1, void* /*userdata2*/)
    {
      auto* data = static_cast<WorkDoneData*>(userdata1);
      *data->status = status;
      *data->done = true;
    };
    workDoneCallbackInfo.userdata1 = &workDoneData;
    wgpuQueueOnSubmittedWorkDone(queue, workDoneCallbackInfo);
    while (!done)
    {
      this->WGPUConfiguration->ProcessEvents();
    }
    if (workStatus != WGPUQueueWorkDoneStatus_Success)
    {
      vtkErrorMacro(<< "Submitted work did not complete!");
    }
  }
  else
  {
    vtkErrorMacro(<< "Cannot wait for completion because this render window failed to obtain a "
                     "queue from device "
                  << device);
    return;
  }
}

//------------------------------------------------------------------------------
int vtkWebGPURenderWindow::SupportsOpenGL()
{
  return 0;
}

//------------------------------------------------------------------------------
const char* vtkWebGPURenderWindow::ReportCapabilities()
{
  static std::string caps = "unknown";
  caps = this->WGPUConfiguration->ReportCapabilities();
  return caps.c_str();
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::InitializeFromCurrentContext()
{
  // TODO: Integrate with dawn::native for d3d12, vulkan and metal swapchain bindings.
  return false;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::ReleaseGraphicsResources(vtkWindow* w)
{
  if (w != this || !this->Renderers)
  {
    return;
  }
  for (auto renderer : vtk::Range(this->Renderers))
  {
    renderer->ReleaseGraphicsResources(this);
  }

  this->DepthCopyPass = nullptr;
  this->DepthCopyPipeline = nullptr;

  this->ReleaseStereoResources();
  this->WGPUPipelineCache->ReleaseGraphicsResources(w);
  this->WGPUTextureCache->ReleaseGraphicsResources(w);
  this->DestroyColorCopyPipeline();
  this->DestroyIdsAttachment();
  this->DestroyDepthStencilAttachment();
  this->DestroyOffscreenColorAttachment();
  if (this->AttachedSharedTexture != nullptr && this->AttachedSharedTexture->IsAccessed())
  {
    this->EndColorAttachmentAccess();
  }
  this->DetachSharedTexture();
  vtkWebGPU::ReleaseAndNull(this->SurfaceTexture, wgpuTextureRelease);
  this->UnconfigureSurface();
  vtkWebGPU::ReleaseAndNull(this->Surface, wgpuSurfaceRelease);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SetWGPUConfiguration(vtkWebGPUConfiguration* config)
{
  if (this->WGPUConfiguration == config)
  {
    return;
  }
  // Release all wgpu objects from the current device.
  const bool reInitialize = this->Initialized;
  if (this->Initialized)
  {
    this->WGPUFinalize();
  }
  vtkSetSmartPointerBodyMacro(WGPUConfiguration, vtkWebGPUConfiguration, config);
  if (reInitialize)
  {
    this->Initialize();
  }
}

//------------------------------------------------------------------------------
std::string vtkWebGPURenderWindow::PreprocessShaderSource(const std::string& source) const
{
  std::istringstream is(source);
  std::ostringstream os;
  std::string line;

  while (std::getline(is, line))
  {
    if (line.find("#include") != std::string::npos)
    {
      auto pieces = vtksys::SystemTools::SplitString(line, ' ');
      if (pieces.size() == 3)
      {
        const auto key = pieces[2].substr(1, pieces[2].size() - 2);
        const auto replacement = this->WGPUShaderDatabase->GetShaderSource(key);
        if (!replacement.empty())
        {
          os << "// Start " << key << '\n';
          os << this->PreprocessShaderSource(replacement) << '\n';
          os << "// End " << key << '\n';
        }
        else
        {
          vtkErrorMacro(<< "Failed to substitute " << line);
        }
      }
    }
    else
    {
      os << line << '\n';
    }
  }
  return os.str();
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkImageData> vtkWebGPURenderWindow::SaveAttachmentToVTI(
  AttachmentTypeForVTISnapshot type)
{
  auto image = vtk::TakeSmartPointer(vtkImageData::New());
  vtkNew<vtkFloatArray> colorF32;
  vtkNew<vtkUnsignedCharArray> colorU8;
  vtkNew<vtkTypeUInt32Array> colorU32;
  std::array<int, 3> dims = { 0, 0, 1 };

  switch (type)
  {
    case AttachmentTypeForVTISnapshot::ColorRGBA:
      dims[0] = wgpuTextureGetWidth(this->ColorAttachment.Texture);
      dims[1] = wgpuTextureGetHeight(this->ColorAttachment.Texture);
      image->SetDimensions(dims.data());
      this->GetRGBAPixelData(0, 0, dims[0] - 1, dims[1] - 1, 0, colorF32, 0);
      image->GetPointData()->SetScalars(colorF32);
      break;
    case AttachmentTypeForVTISnapshot::ColorRGB:
      dims[0] = wgpuTextureGetWidth(this->ColorAttachment.Texture);
      dims[1] = wgpuTextureGetHeight(this->ColorAttachment.Texture);
      image->SetDimensions(dims.data());
      this->GetPixelData(0, 0, dims[0] - 1, dims[1] - 1, 0, colorU8, 0);
      image->GetPointData()->SetScalars(colorU8);
      break;
    case AttachmentTypeForVTISnapshot::Depth:
      dims[0] = wgpuTextureGetWidth(this->DepthStencilAttachment.Texture);
      dims[1] = wgpuTextureGetHeight(this->DepthStencilAttachment.Texture);
      image->SetDimensions(dims.data());
      this->GetZbufferData(0, 0, dims[0] - 1, dims[1] - 1, colorF32);
      image->GetPointData()->SetScalars(colorF32);
      break;
    case AttachmentTypeForVTISnapshot::Ids:
      dims[0] = wgpuTextureGetWidth(this->IdsAttachment.Texture);
      dims[1] = wgpuTextureGetHeight(this->IdsAttachment.Texture);
      image->SetDimensions(dims.data());
      this->GetIdsData(0, 0, dims[0] - 1, dims[1] - 1, colorU32);
      image->GetPointData()->SetScalars(colorU32);
      break;
  }
  return image;
}

//-------------------------------------------------------------------------------------------------
void vtkWebGPURenderWindow::CreateAWindow()
{
  if (!this->HardwareWindow)
  {
    this->SetHardwareWindow(vtk::TakeSmartPointer(vtkHardwareWindow::New()));
  }
  if (this->Interactor)
  {
    this->HardwareWindow->SetInteractor(this->Interactor);
  }
  this->SyncWithHardware();
  this->HardwareWindow->Create();
}

//-------------------------------------------------------------------------------------------------
void vtkWebGPURenderWindow::DestroyWindow()
{
  if (this->HardwareWindow)
  {
    this->HardwareWindow->Destroy();
  }
}

//-------------------------------------------------------------------------------------------------
bool vtkWebGPURenderWindow::EnsureDisplay()
{
  if (!this->HardwareWindow)
  {
    this->HardwareWindow = vtk::TakeSmartPointer(vtkHardwareWindow::New());
  }
  if (this->Interactor && this->Interactor->GetHardwareWindow() != this->HardwareWindow)
  {
    this->HardwareWindow->SetInteractor(this->Interactor);
  }
  return this->HardwareWindow->EnsureDisplay();
}

//-------------------------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SyncWithHardware()
{
  if (!this->HardwareWindow)
  {
    return;
  }
  this->HardwareWindow->SetWindowName(this->GetWindowName());
  int* renderWindowSize = this->GetActualSize();
  int* hardwareWindowSize = this->HardwareWindow->GetSize();
  if (renderWindowSize[0] != hardwareWindowSize[0] || renderWindowSize[1] != hardwareWindowSize[1])
  {
    // Prioritize explicitly set render window size (> 0) over hardware window size
    // This ensures SetSize() calls from user code are respected during initialization
    if (renderWindowSize[0] > 0 && renderWindowSize[1] > 0)
    {
      // Render window size was explicitly set, use it
      this->HardwareWindow->SetSize(renderWindowSize);
    }
    else if (this->HardwareWindow->GetMTime() > this->GetMTime())
    {
      // Hardware window was modified more recently, use its size
      this->Superclass::SetSize(hardwareWindowSize[0], hardwareWindowSize[1]);
    }
    else
    {
      // Fall back to render window size (even if 0)
      this->HardwareWindow->SetSize(renderWindowSize);
    }
  }
  this->HardwareWindow->SetShowWindow(this->GetShowWindow());
  this->HardwareWindow->SetCoverable(this->GetCoverable());
}

//-------------------------------------------------------------------------------------------------
void* vtkWebGPURenderWindow::GetGenericDisplayId()
{
  if (this->HardwareWindow)
  {
    return this->HardwareWindow->GetGenericDisplayId();
  }
  return this->Superclass::GetGenericDisplayId();
}

//-------------------------------------------------------------------------------------------------
void vtkWebGPURenderWindow::SetInteractor(vtkRenderWindowInteractor* rwi)
{
  this->Superclass::SetInteractor(rwi);
  if (this->HardwareWindow)
  {
    this->HardwareWindow->SetInteractor(rwi);
  }
}

//-------------------------------------------------------------------------------------------------
std::string vtkWebGPURenderWindow::MakeDefaultWindowNameWithBackend()
{
  std::string result = "Visualization Toolkit - ";
  if (this->HardwareWindow)
  {
    result += this->HardwareWindow->GetPlatform();
  }
  result += " ";
  if (this->WGPUConfiguration)
  {
    result += this->WGPUConfiguration->GetBackendInUseAsString();
  }
  else
  {
    result += "undefined backend";
  }
  return result;
}

VTK_ABI_NAMESPACE_END
