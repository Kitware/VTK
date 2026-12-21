// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "QVTKWebGPUSharedFrame.h"

#include <rhi/qrhi.h>

#if defined(__APPLE__)
#include "QVTKWebGPUMetalTexture.h"
#include "vtkWebGPUSharedTexture.h"
#include <rhi/qrhi_platform.h>
#endif

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
QVTKWebGPUSharedFrame::~QVTKWebGPUSharedFrame() = default;

//------------------------------------------------------------------------------
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUSharedFrame::create(QRhi* rhi)
{
  if (rhi == nullptr)
  {
    return nullptr;
  }
  switch (rhi->backend())
  {
#if defined(__APPLE__)
    case QRhi::Metal:
      return QVTKWebGPUCreateMetalSharedFrame();
#endif
#if defined(_WIN32)
    case QRhi::D3D11:
      return QVTKWebGPUCreateD3D11SharedFrame();
#endif
#if VTK_QTWEBGPU_SHARE_WITH_OPENGL
    case QRhi::OpenGLES2:
      return QVTKWebGPUCreateOpenGLSharedFrame();
#endif
    default:
      return nullptr;
  }
}

#if defined(__APPLE__)
namespace
{
//------------------------------------------------------------------------------
// An IOSurface, which Qt's Metal device reads as a texture.
class MetalSharedFrame : public QVTKWebGPUSharedFrame
{
public:
  ~MetalSharedFrame() override { this->release(nullptr); }

  int backend() const override { return QRhi::Metal; }

  Status copyFromRenderWindow(
    QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size) override
  {
    if (rhi->backend() != QRhi::Metal ||
      !vtkWebGPUSharedTexture::IsIOSurfaceSupported(renderWindow))
    {
      return Status::Unsupported;
    }
    if (this->Surface.isCreated() && this->Size == size && this->Surface.copyFromRenderWindow())
    {
      return Status::Done;
    }
    // There is no IOSurface of that size yet, or the copy failed because the
    // render window's device changed since the import, for instance because
    // it was finalized and initialized again. Import a new one.
    this->release(nullptr);
    if (!this->Surface.create(renderWindow, size.width(), size.height()) ||
      !this->Surface.copyFromRenderWindow())
    {
      this->release(nullptr);
      return Status::Failed;
    }
    this->Size = size;
    return Status::Done;
  }

  Status copyToTexture(
    QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* target, QRhiResourceUpdateBatch* batch) override
  {
    if (rhi->backend() != QRhi::Metal)
    {
      batch->release();
      return Status::NeedsNewFrame;
    }
    if (!this->RhiTexture)
    {
      const auto* handles = static_cast<const QRhiMetalNativeHandles*>(rhi->nativeHandles());
      if (handles == nullptr || !this->Surface.createMetalTexture(handles->dev))
      {
        batch->release();
        return Status::Failed;
      }
      this->RhiTexture.reset(
        rhi->newTexture(QRhiTexture::RGBA8, this->Size, 1, QRhiTexture::UsedAsTransferSource));
      if (!this->RhiTexture->createFrom(
            { static_cast<quint64>(reinterpret_cast<quintptr>(this->Surface.metalTexture())), 0 }))
      {
        this->releaseQtResources(rhi);
        batch->release();
        return Status::Failed;
      }
    }
    // QRhiWidget records render() in an offscreen frame, and Qt's Metal backend
    // waits for an offscreen frame's command buffer to complete in
    // endOffscreenFrame(), unlike a swapchain frame's. The copy is therefore
    // done before the next copy into the IOSurface, and before a resize
    // releases the texture over it, which Qt's command buffers do not retain.
    batch->copyTexture(target, this->RhiTexture.get());
    cb->resourceUpdate(batch);
    return Status::Done;
  }

  void releaseQtResources(QRhi*) override
  {
    this->RhiTexture.reset();
    this->Surface.releaseMetalTexture();
  }

  void release(QRhi* rhi) override
  {
    this->releaseQtResources(rhi);
    this->Surface.release();
    this->Size = QSize();
  }

private:
  QVTKWebGPUMetalTexture Surface;
  // The IOSurface's texture on Qt's device.
  std::unique_ptr<QRhiTexture> RhiTexture;
};
}

//------------------------------------------------------------------------------
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateMetalSharedFrame()
{
  return std::make_unique<MetalSharedFrame>();
}
#endif

VTK_ABI_NAMESPACE_END
