// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkWebGPUSharedTexture
 * @brief Share the image of a vtkWebGPURenderWindow with another graphics API.
 *
 * vtkWebGPUSharedTexture imports memory that another graphics API allocated as a texture on the
 * device of a vtkWebGPURenderWindow. The render window can render straight into that memory, with
 * vtkWebGPURenderWindow::AttachSharedTexture(), or CopyFromRenderWindow() can copy its image there
 * on the GPU. An application that composites with that API, such as a Qt widget drawn with QRhi,
 * can then show the image without reading it back to the CPU.
 *
 * Three kinds of memory can be imported, each on the platform and Dawn backend that allocates it:
 * a macOS IOSurface (Metal), a Windows NT handle to a DXGI shared texture (Direct3D 12 or 11),
 * and Vulkan memory exported as an opaque file descriptor (Vulkan, on Linux). Importing needs
 * Dawn's shared texture memory extension, so it works only when VTK is built with
 * `VTK_USE_DAWN_WEBGPU`, the loaded WebGPU implementation is Dawn, and the device was created with
 * the features that RequestFeatures() asks for. IsIOSurfaceSupported(),
 * IsDXGISharedHandleSupported() and IsOpaqueFDSupported() tell whether all of that holds.
 *
 * vtkWebGPURenderWindow::Render(), with a texture attached, and CopyFromRenderWindow() wait until
 * the GPU has finished writing, so the other API may read the memory as soon as they return. It
 * must be done reading before the next write starts. Vulkan memory also changes hands with a
 * semaphore and an image layout, which the other API must wait on before its first read of each
 * image; see TakeVkSemaphoreFD().
 *
 * @code{.cpp}
 * vtkWebGPUSharedTexture::RequestFeatures(renderWindow->GetWGPUConfiguration());
 * renderWindow->Initialize();
 * vtkNew<vtkWebGPUSharedTexture> shared;
 * if (vtkWebGPUSharedTexture::IsIOSurfaceSupported(renderWindow) &&
 *   shared->ImportIOSurface(renderWindow, ioSurface))
 * {
 *   renderWindow->AttachSharedTexture(shared);
 *   renderWindow->Render(); // ioSurface now holds the image
 * }
 * @endcode
 *
 * @sa vtkWebGPURenderWindow::AttachSharedTexture
 */

#ifndef vtkWebGPUSharedTexture_h
#define vtkWebGPUSharedTexture_h

#include "vtkObject.h"
#include "vtkRenderingWebGPUModule.h" // for export macro
#include "vtk_wgpu.h"                 // for webgpu C API

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPUConfiguration;
class vtkWebGPURenderWindow;

class VTKRENDERINGWEBGPU_EXPORT vtkWebGPUSharedTexture : public vtkObject
{
public:
  static vtkWebGPUSharedTexture* New();
  vtkTypeMacro(vtkWebGPUSharedTexture, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Ask `configuration` for the device features that importing needs. Call it before the
   * configuration creates its device, that is before the render window is initialized. Does
   * nothing on a build or platform that cannot import.
   */
  static void RequestFeatures(vtkWebGPUConfiguration* configuration);

  /**
   * Whether an IOSurface can be imported on the device of `renderWindow`, which must be
   * initialized.
   */
  static bool IsIOSurfaceSupported(vtkWebGPURenderWindow* renderWindow);

  /**
   * Import `ioSurface`, an `IOSurfaceRef`, as a texture on the device of `renderWindow`,
   * replacing the memory imported before. The surface must use the `'RGBA'` pixel format with
   * 4 bytes per pixel, the layout of the render window's color attachment. Returns false, after
   * reporting an error, when the surface cannot be imported.
   */
  bool ImportIOSurface(vtkWebGPURenderWindow* renderWindow, void* ioSurface);

  /**
   * Whether a DXGI shared handle can be imported on the device of `renderWindow`, which must be
   * initialized.
   */
  static bool IsDXGISharedHandleSupported(vtkWebGPURenderWindow* renderWindow);

  /**
   * Import `handle`, a Windows NT `HANDLE` to a shared Direct3D texture, on the device of
   * `renderWindow`, replacing the memory imported before. The texture must be on the render
   * window's adapter, use `DXGI_FORMAT_R8G8B8A8_UNORM`, have one mip level, and allow
   * simultaneous access, as a Direct3D 11 texture created with `D3D11_RESOURCE_MISC_SHARED` and
   * `D3D11_RESOURCE_MISC_SHARED_NTHANDLE` does; Opaque also needs `D3D11_BIND_RENDER_TARGET`, and
   * attaching it to the render window `D3D11_BIND_SHADER_RESOURCE` too. The caller keeps ownership
   * of `handle`. Returns false, after reporting an error, when the texture cannot be imported.
   */
  bool ImportDXGISharedHandle(vtkWebGPURenderWindow* renderWindow, void* handle);

  /**
   * Whether Vulkan memory exported as an opaque file descriptor can be imported on the device of
   * `renderWindow`, which must be initialized.
   */
  static bool IsOpaqueFDSupported(vtkWebGPURenderWindow* renderWindow);

  /**
   * Import Vulkan memory exported as an opaque file descriptor, `memoryFD`, on the device of
   * `renderWindow`, replacing the memory imported before. The memory must have been allocated on
   * the render window's physical device for an image described by `vkImageCreateInfo`, a
   * `const VkImageCreateInfo*` with a `VkExternalMemoryImageCreateInfo` chained, of format
   * `VK_FORMAT_R8G8B8A8_UNORM` and with `VK_IMAGE_USAGE_TRANSFER_DST_BIT`; Opaque also needs
   * `VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT`, and attaching it to the render window
   * `VK_IMAGE_USAGE_TRANSFER_SRC_BIT` and `VK_IMAGE_USAGE_SAMPLED_BIT` too. `memoryTypeIndex` and
   * `allocationSize` are those of the allocation, and `dedicatedAllocation` tells whether it is
   * dedicated to that image. The caller keeps ownership of `memoryFD`. Returns false, after
   * reporting an error, when the memory cannot be imported.
   */
  bool ImportOpaqueFD(vtkWebGPURenderWindow* renderWindow, const void* vkImageCreateInfo,
    int memoryFD, unsigned int memoryTypeIndex, vtkTypeUInt64 allocationSize,
    bool dedicatedAllocation);

  /**
   * After a render or a copy into memory imported with ImportOpaqueFD(), a file descriptor of the
   * binary Vulkan semaphore that it signaled, which the caller now owns, or -1. Dawn hands the
   * memory over with it in the layout GetVkImageLayout() returns, so the other API must wait on
   * the semaphore with that layout before it reads the image, for instance with
   * `glWaitSemaphoreEXT()`. A semaphore that is not taken is closed by the next write. Reading the
   * pixels of a render window that this texture is attached to hands the memory over anew: take
   * the semaphore and the layout after that.
   */
  int TakeVkSemaphoreFD();

  /**
   * The `VkImageLayout` in which Dawn last handed memory imported with ImportOpaqueFD() over, or 0
   * (`VK_IMAGE_LAYOUT_UNDEFINED`).
   */
  int GetVkImageLayout() const;

  /**
   * Copy the last image the render window rendered into the shared memory, and wait until the
   * GPU has finished the copy, so that the other API can read the memory as soon as this returns.
   * The image and the memory must have the same size. Returns false when there is nothing to
   * copy into, the sizes differ, or the render window's device is not the one the memory was
   * imported on, for instance after the render window was finalized; import the memory again
   * then. Does nothing when the render window rendered that image into this memory already.
   */
  bool CopyFromRenderWindow();

  ///@{
  /**
   * When on, the alpha of every pixel of the shared memory is set to 1 after each render or copy
   * into it, as an opaque window shows the image whatever the background alpha of its renderers, 0
   * by default. The shared memory must then allow rendering into it, as an IOSurface does. Off by
   * default: the shared memory gets the alpha of the render window's image.
   */
  vtkSetMacro(Opaque, bool);
  vtkGetMacro(Opaque, bool);
  vtkBooleanMacro(Opaque, bool);
  ///@}

  /**
   * Release the imported memory, after detaching this texture from the render window. Importing
   * other memory does this first.
   */
  void ReleaseResources();

  ///@{
  /**
   * Size of the imported memory in pixels, or 0 when nothing is imported.
   */
  int GetWidth() const;
  int GetHeight() const;
  ///@}

protected:
  vtkWebGPUSharedTexture();
  ~vtkWebGPUSharedTexture() override;

  bool Opaque = false;

private:
  vtkWebGPUSharedTexture(const vtkWebGPUSharedTexture&) = delete;
  void operator=(const vtkWebGPUSharedTexture&) = delete;

  friend class vtkWebGPURenderWindow;

  ///@{
  /**
   * The GPU may use GetTexture() only between BeginAccess() and EndAccess(). With `keepContents`
   * off, BeginAccess() may drop what the memory holds. EndAccess() hands the memory over to the
   * other API, once the commands that use it are submitted. Both report an error and return false
   * when they fail.
   */
  bool BeginAccess(bool keepContents);
  bool EndAccess();
  bool IsAccessed() const;
  ///@}

  WGPUTexture GetTexture() const;
  bool IsImportedOnDeviceOf(vtkWebGPURenderWindow* renderWindow) const;

  /**
   * With Opaque on, encode a pass that sets the alpha of every pixel to 1. Returns false on error.
   */
  bool EncodeOpaque(WGPUCommandEncoder encoder);

  struct vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

VTK_ABI_NAMESPACE_END
#endif
