// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class QVTKWebGPUSharedFrame
 * @brief The image of a WebGPU render window in GPU memory that Qt's QRhi can read.
 *
 * QVTKWebGPUWidget copies each image of its render window into memory that the render window's
 * device and Qt's graphics device share, and Qt copies it from there into the widget's texture, so
 * the image never goes through the CPU. How the memory is allocated and shared depends on the
 * platform and on Qt's graphics API:
 *
 * - Metal (macOS): an IOSurface.
 * - Direct3D 11 (Windows): a texture created on Qt's device and shared through an NT handle.
 * - OpenGL (Linux): Vulkan memory exported as a file descriptor, which OpenGL imports with
 *   `GL_EXT_memory_object_fd` and receives with `GL_EXT_semaphore_fd`.
 *
 * The memory keeps the image until the next copy, whatever happens to the render window in
 * between. Both sides wait for the GPU around each copy: copyFromRenderWindow() until Dawn has
 * written the memory, copyToTexture() until Qt has read it, so neither needs to fence the other.
 *
 * This is a private class of the module; it is not installed.
 */

#ifndef QVTKWebGPUSharedFrame_h
#define QVTKWebGPUSharedFrame_h

#include "vtkABINamespace.h"

#include <QSize>

#include <memory> // for std::unique_ptr

class QRhi;
class QRhiCommandBuffer;
class QRhiResourceUpdateBatch;
class QRhiTexture;

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPURenderWindow;

class QVTKWebGPUSharedFrame
{
public:
  /**
   * The shared frame for the graphics API of `rhi` on this platform, or nullptr when there is
   * none.
   */
  static std::unique_ptr<QVTKWebGPUSharedFrame> create(QRhi* rhi);

  virtual ~QVTKWebGPUSharedFrame();

  /**
   * The QRhi::Implementation it works with.
   */
  virtual int backend() const = 0;

  enum class Status
  {
    /// Done.
    Done,
    /// The render window's device or Qt's cannot share memory this way; nothing was attempted.
    Unsupported,
    /// Sharing should have worked but did not.
    Failed,
    /// The frame cannot be shown on Qt's current device; a new frame can.
    NeedsNewFrame,
  };

  /**
   * Copy the last image of `renderWindow`, of `size` pixels, into the shared memory, with an
   * alpha of 1, and wait until the GPU has done so. Allocates and imports the memory first when
   * there is none of that size on the render window's device. `rhi` is Qt's QRhi.
   */
  virtual Status copyFromRenderWindow(
    QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size) = 0;

  /**
   * Copy the frame into `target`, a texture of the frame's size on Qt's device, recording the copy
   * in `batch` or directly on `cb`. Takes `batch`, which it submits to `cb` or releases. Returns
   * Done once Qt's GPU has finished the copy.
   */
  virtual Status copyToTexture(
    QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* target, QRhiResourceUpdateBatch* batch) = 0;

  /**
   * Release what belongs to Qt's QRhi, which is going away, keeping the frame. `rhi` is that QRhi.
   */
  virtual void releaseQtResources(QRhi* rhi) = 0;

  /**
   * Release the shared memory and everything over it. `rhi` is Qt's current QRhi, or nullptr.
   */
  virtual void release(QRhi* rhi) = 0;

  /**
   * Size of the shared memory, empty when there is none.
   */
  QSize size() const { return this->Size; }

protected:
  QVTKWebGPUSharedFrame() = default;
  QSize Size;

private:
  QVTKWebGPUSharedFrame(const QVTKWebGPUSharedFrame&) = delete;
  QVTKWebGPUSharedFrame& operator=(const QVTKWebGPUSharedFrame&) = delete;
};

#if defined(__APPLE__)
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateMetalSharedFrame();
#endif
#if defined(_WIN32)
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateD3D11SharedFrame();
#endif
#if defined(VTK_QTWEBGPU_SHARE_WITH_OPENGL)
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateOpenGLSharedFrame();
#endif

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: QVTKWebGPUSharedFrame.h
