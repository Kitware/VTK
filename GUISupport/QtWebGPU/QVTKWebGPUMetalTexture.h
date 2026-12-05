// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class QVTKWebGPUMetalTexture
 * @brief An IOSurface seen both by a WebGPU render window and by Qt's Metal device.
 *
 * QVTKWebGPUWidget copies each image of its render window into the IOSurface on the GPU, and Qt
 * reads it as a Metal texture, so the image never goes through the CPU. The IOSurface keeps the
 * image until the next copy, whatever happens to the render window or to Qt's device in between.
 * macOS only.
 *
 * This is a private class of the module; it is not installed.
 */

#ifndef QVTKWebGPUMetalTexture_h
#define QVTKWebGPUMetalTexture_h

#include "vtkABINamespace.h"
#include "vtkNew.h"                 // for vtkNew
#include "vtkWebGPUSharedTexture.h" // for vtkWebGPUSharedTexture

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPURenderWindow;

class QVTKWebGPUMetalTexture
{
public:
  QVTKWebGPUMetalTexture() = default;
  ~QVTKWebGPUMetalTexture();
  QVTKWebGPUMetalTexture(const QVTKWebGPUMetalTexture&) = delete;
  QVTKWebGPUMetalTexture& operator=(const QVTKWebGPUMetalTexture&) = delete;

  /**
   * Create an IOSurface of the given size and import it on the device of `renderWindow`.
   * Releases what was created before. Returns false if either step fails.
   */
  bool create(vtkWebGPURenderWindow* renderWindow, int width, int height);

  /**
   * Release the IOSurface and both textures over it.
   */
  void release();

  /**
   * Whether an IOSurface was created.
   */
  bool isCreated() const { return this->Surface != nullptr; }

  /**
   * Copy the render window's last image into the IOSurface, with an alpha of 1. When this returns
   * true, the GPU has finished the copy.
   */
  bool copyFromRenderWindow();

  /**
   * Create a texture over the IOSurface on `metalDevice`, an `id<MTLDevice>`, replacing the one
   * created before. Returns false if there is no IOSurface or the device cannot use it.
   */
  bool createMetalTexture(void* metalDevice);

  /**
   * Release the texture over the IOSurface on Qt's device, keeping the IOSurface and its image.
   */
  void releaseMetalTexture();

  /**
   * The `id<MTLTexture>` over the IOSurface, or nullptr.
   */
  void* metalTexture() const { return this->MetalTexture; }

  int width() const { return this->Width; }
  int height() const { return this->Height; }

private:
  void* Surface = nullptr;      // IOSurfaceRef
  void* MetalTexture = nullptr; // id<MTLTexture>, retained
  vtkNew<vtkWebGPUSharedTexture> Shared;
  int Width = 0;
  int Height = 0;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: QVTKWebGPUMetalTexture.h
