// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "QVTKWebGPUWidget.h"

#include <QEvent>
#include <QImage>
#include <QResizeEvent>
#include <QScopedValueRollback>

#if VTK_QTWEBGPU_USE_QRHIWIDGET
#include <QtDebug>
#include <rhi/qrhi.h>

#include "QVTKWebGPUSharedFrame.h"
#else
#include <QPaintEvent>
#include <QPainter>
#endif

#include "QVTKInteractor.h"
#include "QVTKInteractorAdapter.h"
#include "vtkCollectionRange.h"
#include "vtkCommand.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#if VTK_QTWEBGPU_USE_QRHIWIDGET
#include "vtkWebGPUSharedTexture.h"
#endif

#include <cstring>
#include <memory>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
void EnsureWebGPUObjectFactoryPreference()
{
  constexpr const char* webgpuPreference = "RenderingBackend=WebGPU";
  std::string preferences = vtkObjectFactory::GetPreferences();
  if (preferences == webgpuPreference ||
    preferences.rfind(std::string(webgpuPreference) + ';', 0) == 0)
  {
    return;
  }

  std::string updatedPreferences = webgpuPreference;
  std::size_t start = 0;
  while (start < preferences.size())
  {
    const auto end = preferences.find(';', start);
    const auto entry =
      preferences.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!entry.empty() && entry.rfind("RenderingBackend=", 0) != 0)
    {
      updatedPreferences += ';';
      updatedPreferences += entry;
    }
    if (end == std::string::npos)
    {
      break;
    }
    start = end + 1;
  }

  vtkObjectFactory::SetPreferences(updatedPreferences);
}
}

#if VTK_QTWEBGPU_USE_QRHIWIDGET
//------------------------------------------------------------------------------
// The widget keeps the last image the render window rendered, its frame, from
// the end of that render until the next one. What Qt shows then depends neither
// on the state of the render window at paint time, which a resize or Finalize()
// changes, nor on renders that are not meant to be seen. The frame is in
// memory shared with Qt's graphics device when possible (see
// QVTKWebGPUSharedFrame), in a QImage otherwise.
struct QVTKWebGPUWidget::QVTKInternals
{
  // Qt's QRhi from initialize() to releaseResources(), the only time a frame
  // may use it outside of render(). Qt keeps returning the old one from rhi()
  // after releasing it, for instance once the widget moved to another window.
  QRhi* Rhi = nullptr;
  // Size of the frame in pixels; empty when there is none.
  QSize FrameSize;
  // The frame was not handed to Qt yet.
  bool FrameIsNew = false;
  // The color texture was created in this paint and holds nothing yet.
  bool TextureIsNew = false;
  // The frame is in GPUFrame rather than in Image.
  bool ZeroCopy = false;
  QImage Image;
  // Image has its bottom row first, as an OpenGL texture does, rather than its top row.
  bool ImageBottomRowFirst = false;

  // Off, until Qt's QRhi changes, once sharing memory with Qt failed, so that
  // it is not retried every frame.
  bool TryGPU = true;
  std::unique_ptr<QVTKWebGPUSharedFrame> GPUFrame;

  bool hasFrame() const { return !this->FrameSize.isEmpty(); }

  // Release what belongs to Qt's QRhi, which is going away. The frame stays.
  void releaseQtResources()
  {
    if (this->GPUFrame)
    {
      this->GPUFrame->releaseQtResources(this->Rhi);
    }
  }

  void releaseGPUCopy()
  {
    if (this->GPUFrame)
    {
      this->GPUFrame->release(this->Rhi);
    }
    this->ZeroCopy = false;
  }

  // Keep the image that `renderWindow` just rendered. `rhi` is Qt's QRhi, or
  // nullptr before the widget is first painted.
  void keepFrame(QRhi* rhi, vtkWebGPURenderWindow* renderWindow)
  {
    this->FrameSize = QSize();
    this->FrameIsNew = false;
    this->Image = QImage();
    // The size of the color attachment. GetSize() multiplies it by the tile
    // scale, which vtkWindowToImageFilter raises to capture an enlarged image.
    const int* size = renderWindow->GetActualSize();
    const QSize frameSize(size[0], size[1]);
    // There is nothing to keep when the render did not happen, for instance
    // because there is no device.
    vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
    if (frameSize.isEmpty() || configuration == nullptr || configuration->GetDevice() == nullptr ||
      renderWindow->GetOffscreenColorAttachmentTexture() == nullptr)
    {
      this->releaseGPUCopy();
      return;
    }
    this->ZeroCopy = this->copyOnGPU(rhi, renderWindow, frameSize);
    if (!this->ZeroCopy && !this->copyThroughCPU(rhi, renderWindow, frameSize))
    {
      return;
    }
    this->FrameSize = frameSize;
    this->FrameIsNew = true;
  }

  // Copy the image into memory shared with Qt. Returns false when that is not
  // possible.
  bool copyOnGPU(QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size)
  {
    if (!this->TryGPU || rhi == nullptr)
    {
      this->releaseGPUCopy();
      return false;
    }
    if (!this->GPUFrame || this->GPUFrame->backend() != rhi->backend())
    {
      this->releaseGPUCopy();
      this->GPUFrame = QVTKWebGPUSharedFrame::create(rhi);
      if (!this->GPUFrame)
      {
        // This platform shares nothing with Qt's graphics API.
        return false;
      }
    }
    switch (this->GPUFrame->copyFromRenderWindow(rhi, renderWindow, size))
    {
      case QVTKWebGPUSharedFrame::Status::Done:
        return true;
      case QVTKWebGPUSharedFrame::Status::Failed:
        qWarning() << "QVTKWebGPUWidget: cannot share GPU memory with Qt; reading every frame "
                      "back to the CPU instead.";
        this->TryGPU = false;
        break;
      default:
        // The render window's device or Qt's cannot share memory.
        break;
    }
    this->releaseGPUCopy();
    return false;
  }

  // Read the image back into Image.
  bool copyThroughCPU(QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size)
  {
    const int width = size.width();
    const int height = size.height();
    // Rows come back bottom to top, as VTK orders them.
    unsigned char* pixels =
      renderWindow->GetRGBACharPixelData(0, 0, width - 1, height - 1, /*front=*/1);
    if (pixels == nullptr)
    {
      return false;
    }
    // A texture that OpenGL renders into has its bottom row first, as VTK's
    // pixels do. The other APIs put the top row first.
    this->ImageBottomRowFirst = rhi != nullptr && rhi->isYUpInFramebuffer();
    this->Image = QImage(width, height, QImage::Format_RGBA8888);
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height; ++row)
    {
      uchar* line = this->Image.scanLine(this->ImageBottomRowFirst ? row : height - 1 - row);
      std::memcpy(line, pixels + row * rowBytes, rowBytes);
      // The widget is opaque, as QVTKOpenGLNativeWidget is, which sets the
      // alpha of its framebuffer to 1. VTK leaves the alpha of the background
      // at the renderers' background alpha, 0 by default, which would show in
      // grabFramebuffer() and in a translucent window.
      for (std::size_t alpha = 3; alpha < rowBytes; alpha += 4)
      {
        line[alpha] = 255;
      }
    }
    delete[] pixels;
    return true;
  }

  // Copy the frame into `target`, which has the frame's size, with `batch` or on
  // `cb`. Takes `batch`. Returns false when that is not possible.
  bool copyFrame(
    QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* target, QRhiResourceUpdateBatch* batch)
  {
    if (this->ZeroCopy)
    {
      // After a move to another top-level window, Qt may draw with another
      // graphics API, which the shared memory cannot reach.
      QVTKWebGPUSharedFrame::Status status = QVTKWebGPUSharedFrame::Status::NeedsNewFrame;
      if (this->GPUFrame && this->GPUFrame->backend() == rhi->backend())
      {
        status = this->GPUFrame->copyToTexture(rhi, cb, target, batch);
      }
      else
      {
        batch->release();
      }
      switch (status)
      {
        case QVTKWebGPUSharedFrame::Status::Done:
          return true;
        case QVTKWebGPUSharedFrame::Status::NeedsNewFrame:
          // Qt's device changed since the frame was shared, and this memory
          // cannot be handed to the new one; a new frame can.
          break;
        default:
          qWarning() << "QVTKWebGPUWidget: Qt cannot use the shared GPU memory; reading every "
                        "frame back to the CPU instead.";
          this->TryGPU = false;
          break;
      }
      this->releaseGPUCopy();
      if (this->Image.isNull())
      {
        this->FrameSize = QSize();
        return false;
      }
      // Show the copy of the frame read back when the previous QRhi went away.
      batch = rhi->nextResourceUpdateBatch();
    }
    if (this->Image.isNull())
    {
      batch->release();
      return false;
    }
    if (this->ImageBottomRowFirst == rhi->isYUpInFramebuffer())
    {
      batch->uploadTexture(target, this->Image);
      cb->resourceUpdate(batch);
      return true;
    }
    // The frame was read back before the widget was first painted, or for
    // another QRhi.
    const int height = this->Image.height();
    QImage flipped(this->Image.size(), this->Image.format());
    for (int row = 0; row < height; ++row)
    {
      std::memcpy(flipped.scanLine(row), this->Image.constScanLine(height - 1 - row),
        static_cast<std::size_t>(this->Image.bytesPerLine()));
    }
    batch->uploadTexture(target, flipped);
    cb->resourceUpdate(batch);
    return true;
  }

  // Read a frame that is in shared memory back into Image, through `texture`,
  // Qt's color texture on `rhi`, which is going away. The memory may not reach
  // the next QRhi, which can then show this copy rather than nothing until the
  // next render, which an application that disabled rendering on the
  // interactor does not do on its own.
  void readBackBeforeRelease(QRhi* rhi, QRhiTexture* texture)
  {
    if (!this->ZeroCopy || !this->hasFrame() || rhi == nullptr)
    {
      return;
    }
    // A frame rendered at another size since the last paint, for instance
    // after a change of the custom device pixel ratio, does not fit Qt's
    // texture yet; it goes through a texture of its own size.
    std::unique_ptr<QRhiTexture> frameTexture;
    if (texture == nullptr || texture->pixelSize() != this->FrameSize)
    {
      frameTexture.reset(rhi->newTexture(QRhiTexture::RGBA8, this->FrameSize, 1,
        QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
      if (!frameTexture->create())
      {
        return;
      }
      texture = frameTexture.get();
    }
    QRhiCommandBuffer* cb = nullptr;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess)
    {
      return;
    }
    // Qt's texture holds the frame unless the frame is newer than the last
    // paint, or the texture newer than the frame.
    bool inTexture = !frameTexture && !this->FrameIsNew && !this->TextureIsNew;
    if (!inTexture)
    {
      inTexture =
        this->copyFrame(rhi, cb, texture, rhi->nextResourceUpdateBatch()) && this->ZeroCopy;
    }
    // Value-initialized: a readback that does not complete leaves it as is.
    QRhiReadbackResult result{};
    if (inTexture)
    {
      QRhiResourceUpdateBatch* batch = rhi->nextResourceUpdateBatch();
      batch->readBackTexture(QRhiReadbackDescription(texture), &result);
      cb->resourceUpdate(batch);
    }
    rhi->endOffscreenFrame();
    if (!inTexture || result.pixelSize != this->FrameSize || result.format != QRhiTexture::RGBA8)
    {
      return;
    }
    // Rows are as the texture stores them: the bottom one first with OpenGL.
    const int width = this->FrameSize.width();
    const int height = this->FrameSize.height();
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    const auto* pixels = reinterpret_cast<const uchar*>(result.data.constData());
    this->Image = QImage(width, height, QImage::Format_RGBA8888);
    for (int row = 0; row < height; ++row)
    {
      std::memcpy(this->Image.scanLine(row), pixels + row * rowBytes, rowBytes);
    }
    this->ImageBottomRowFirst = rhi->isYUpInFramebuffer();
  }
};
#else
//------------------------------------------------------------------------------
// The widget keeps the last image the render window rendered, read back into a
// QImage, from the end of that render until the next one, and paints it. What
// it paints then depends neither on the state of the render window at paint
// time nor on renders that are not meant to be seen.
struct QVTKWebGPUWidget::QVTKInternals
{
  QImage Image;

  // Read the image that `renderWindow` just rendered into Image. Returns false
  // when there is none.
  bool keepFrame(vtkWebGPURenderWindow* renderWindow, double devicePixelRatio)
  {
    // The size of the color attachment. GetSize() multiplies it by the tile
    // scale, which vtkWindowToImageFilter raises to capture an enlarged image.
    const int* size = renderWindow->GetActualSize();
    const int width = size[0];
    const int height = size[1];
    // There is nothing to read when the render did not happen, for instance
    // because there is no device.
    vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
    if (width <= 0 || height <= 0 || configuration == nullptr ||
      configuration->GetDevice() == nullptr ||
      renderWindow->GetOffscreenColorAttachmentView() == nullptr)
    {
      return false;
    }

    // Rows come back bottom to top, as VTK orders them.
    unsigned char* pixels =
      renderWindow->GetRGBACharPixelData(0, 0, width - 1, height - 1, /*front=*/1);
    if (pixels == nullptr)
    {
      return false;
    }

    if (this->Image.width() != width || this->Image.height() != height)
    {
      this->Image = QImage(width, height, QImage::Format_RGBX8888);
    }
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height; ++row)
    {
      uchar* line = this->Image.scanLine(height - 1 - row);
      std::memcpy(line, pixels + row * rowBytes, rowBytes);
      // The widget is opaque, as QVTKOpenGLNativeWidget is, which sets the
      // alpha of its framebuffer to 1. VTK leaves the alpha of the background
      // at the renderer's background alpha, 0 by default, which shows when the
      // widget is drawn into a transparent image or under a
      // QGraphicsOpacityEffect.
      for (std::size_t alpha = 3; alpha < rowBytes; alpha += 4)
      {
        line[alpha] = 255;
      }
    }
    delete[] pixels;
    this->Image.setDevicePixelRatio(devicePixelRatio);
    return true;
  }
};
#endif

//------------------------------------------------------------------------------
QVTKWebGPUWidget::QVTKWebGPUWidget(QWidget* parentWdg, Qt::WindowFlags f)
  : Superclass(parentWdg, f)
  , DefaultCursor(QCursor(Qt::ArrowCursor))
  , Internals(std::make_unique<QVTKInternals>())
{
  EnsureWebGPUObjectFactoryPreference();

#if !VTK_QTWEBGPU_USE_QRHIWIDGET
  // paintEvent() covers the whole widget with the rendered image.
  this->setAttribute(Qt::WA_OpaquePaintEvent);
#endif

  // default to strong focus
  this->setFocusPolicy(Qt::StrongFocus);
  this->setMouseTracking(true);

  // Create the render window. It renders into its offscreen color attachment
  // only, so it needs no window or surface of its own; the widget hands the
  // image in that attachment to Qt.
  this->RenderWindow = vtkSmartPointer<vtkWebGPURenderWindow>::New();
  this->RenderWindow->SetShowWindow(false);
  this->RenderWindow->SetUseOffScreenBuffers(true);
#if VTK_QTWEBGPU_USE_QRHIWIDGET
  // Lets the device share textures with Qt where the platform allows it.
  vtkWebGPUSharedTexture::RequestFeatures(this->RenderWindow->GetWGPUConfiguration());
#endif
  this->FrameObserverId = this->RenderWindow->AddObserver(
    vtkCommand::WindowFrameEvent, this, &QVTKWebGPUWidget::renderWindowFrame);

  // Create interactor adapter
  this->InteractorAdapter = std::make_unique<QVTKInteractorAdapter>(this);

  // Create a default interactor
  vtkNew<QVTKInteractor> iren;
  this->RenderWindow->SetInteractor(iren);

  // Set default interactor style
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  iren->SetInteractorStyle(style);

  // Enable Qt gesture events
  this->grabGesture(Qt::PinchGesture);
  this->grabGesture(Qt::PanGesture);
  this->grabGesture(Qt::TapGesture);
  this->grabGesture(Qt::TapAndHoldGesture);
  this->grabGesture(Qt::SwipeGesture);
}

//------------------------------------------------------------------------------
QVTKWebGPUWidget::~QVTKWebGPUWidget()
{
  // Explicitly destroy the InteractorAdapter first to prevent it from receiving
  // events during widget destruction. When the unique_ptr deletes the adapter,
  // Qt sends a ChildRemoved event which could otherwise try to use the adapter.
  this->InteractorAdapter.reset();

#if VTK_QTWEBGPU_USE_QRHIWIDGET
  // The shared texture lives on the render window's device.
  this->Internals->releaseGPUCopy();
#endif

  if (this->RenderWindow)
  {
    this->RenderWindow->RemoveObserver(this->FrameObserverId);
    this->RenderWindow->Finalize();
  }
}

//------------------------------------------------------------------------------
vtkWebGPURenderWindow* QVTKWebGPUWidget::renderWindow() const
{
  return this->RenderWindow;
}

//------------------------------------------------------------------------------
QVTKInteractor* QVTKWebGPUWidget::interactor() const
{
  return this->RenderWindow ? QVTKInteractor::SafeDownCast(this->RenderWindow->GetInteractor())
                            : nullptr;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::setEnableHiDPI(bool enable)
{
  this->EnableHiDPI = enable;
  this->updateSize();
  this->update();
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::setUnscaledDPI(int dpi)
{
  this->UnscaledDPI = dpi;
  this->updateSize();
  this->update();
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::setCustomDevicePixelRatio(double cdpr)
{
  this->CustomDevicePixelRatio = cdpr;
  this->updateSize();
  this->update();
}

//------------------------------------------------------------------------------
double QVTKWebGPUWidget::effectiveDevicePixelRatio() const
{
  return this->CustomDevicePixelRatio > 0.0 ? this->CustomDevicePixelRatio
                                            : this->devicePixelRatioF();
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::setDefaultCursor(const QCursor& cursor)
{
  this->DefaultCursor = cursor;
  this->setCursor(cursor);
}

//------------------------------------------------------------------------------
bool QVTKWebGPUWidget::isZeroCopy() const
{
#if VTK_QTWEBGPU_USE_QRHIWIDGET
  return this->Internals->ZeroCopy;
#else
  return false;
#endif
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::initializeWebGPU()
{
  if (this->Initialized || !this->RenderWindow)
  {
    return;
  }

  this->updateSize();
  // A render before the widget was first painted, for instance before show(),
  // initialized the render window already. Initializing it again would create
  // new attachments without releasing the old ones.
  if (!this->RenderWindow->GetInitialized())
  {
    this->RenderWindow->Initialize();
  }
  if (auto* iren = this->interactor(); iren && !iren->GetInitialized())
  {
    iren->Initialize();
  }

  this->Initialized = true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::updateSize()
{
  if (!this->RenderWindow)
  {
    return;
  }

  const double dpr = this->effectiveDevicePixelRatio();
  const int deviceWidth = static_cast<int>(this->width() * dpr);
  const int deviceHeight = static_cast<int>(this->height() * dpr);

  // Mouse positions reach VTK in device pixels.
  if (this->InteractorAdapter)
  {
    this->InteractorAdapter->SetDevicePixelRatio(dpr);
  }

  if (auto* iren = this->RenderWindow->GetInteractor())
  {
    iren->UpdateSize(deviceWidth, deviceHeight);
    iren->InvokeEvent(vtkCommand::ConfigureEvent);
  }
  else
  {
    this->RenderWindow->SetSize(deviceWidth, deviceHeight);
  }

  if (this->EnableHiDPI)
  {
    this->RenderWindow->SetDPI(static_cast<int>(this->UnscaledDPI * dpr));
  }
  else
  {
    this->RenderWindow->SetDPI(this->UnscaledDPI);
  }

  // The image no longer matches the widget; render a new one at the next paint.
  this->DoRenderInPaint = true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::renderWindowFrame(vtkObject*, unsigned long, void*)
{
  // A frame in the back buffer that is not swapped is not meant to be seen. The
  // OpenGL hardware selector renders so; the WebGPU one keeps swapping on, so a
  // render for a selection is recognized by the selector set on its renderer.
  if (this->RenderWindow->GetDoubleBuffer() && !this->RenderWindow->GetSwapBuffers())
  {
    return;
  }
  for (vtkRenderer* renderer : vtk::Range(this->RenderWindow->GetRenderers()))
  {
    if (renderer->GetSelector() != nullptr)
    {
      return;
    }
  }

  // The color attachment takes the window's size at the start of a render or
  // of SetPixelData(). A frame drawn after a resize without either, as a rubber
  // band can be, still has the old size, which the window's readback no longer
  // matches; keep the image shown until the attachment has the window's size.
  int attachmentSize[2];
  this->RenderWindow->GetOffscreenColorAttachmentSize(attachmentSize);
  const int* actualSize = this->RenderWindow->GetActualSize();
  if (attachmentSize[0] != actualSize[0] || attachmentSize[1] != actualSize[1])
  {
    return;
  }

  // Keep the image even while the widget is hidden: an application that
  // disabled rendering on the interactor may not render again when it is shown.
  if (!this->keepFrame())
  {
    return;
  }
  this->DoRenderInPaint = false;
  if (!this->InPaint)
  {
    this->update();
  }
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::renderForPaint()
{
  if (!this->Initialized)
  {
    this->initializeWebGPU();
  }

  if (this->DoRenderInPaint)
  {
    QScopedValueRollback<bool> inPaint(this->InPaint, true);
    // Go through the interactor so that an application that disabled rendering
    // on it (vtkRenderWindowInteractor::EnableRenderOff) keeps control of when
    // the scene renders.
    if (auto* iren = this->RenderWindow->GetInteractor())
    {
      iren->Render();
    }
    else
    {
      this->RenderWindow->Render();
    }
  }
  this->DoRenderInPaint = false;
}

#if VTK_QTWEBGPU_USE_QRHIWIDGET
//------------------------------------------------------------------------------
bool QVTKWebGPUWidget::keepFrame()
{
  auto& internals = *this->Internals;
  internals.keepFrame(internals.Rhi, this->RenderWindow);
  if (!internals.hasFrame())
  {
    return false;
  }
  // Qt's texture takes the size of the frame, which is copied into it as is.
  // When the widget's size differs, because rendering is disabled after a
  // resize or a custom device pixel ratio is set, Qt scales the texture.
  if (this->fixedColorBufferSize() != internals.FrameSize)
  {
    this->setFixedColorBufferSize(internals.FrameSize);
  }
  return true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::initialize(QRhiCommandBuffer*)
{
  this->Internals->Rhi = this->rhi();
  this->Internals->TextureIsNew = true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::render(QRhiCommandBuffer* cb)
{
  this->renderForPaint();

  auto& internals = *this->Internals;
  const bool textureIsNew = internals.TextureIsNew;
  internals.TextureIsNew = false;

  QRhi* rhi = this->rhi();
  QRhiTexture* target = this->colorTexture();
  // Copy the frame when it or the texture is new, once the texture has taken
  // the frame's size.
  if ((internals.FrameIsNew || textureIsNew) && internals.hasFrame() && target != nullptr &&
    target->pixelSize() == internals.FrameSize)
  {
    if (internals.copyFrame(rhi, cb, target, rhi->nextResourceUpdateBatch()))
    {
      internals.FrameIsNew = false;
      return;
    }
    if (!internals.hasFrame())
    {
      // Qt could not take the frame from the shared memory; render a new one,
      // which goes through the CPU if sharing failed.
      this->DoRenderInPaint = true;
      this->update();
    }
  }

  if (textureIsNew)
  {
    // Clear a new texture rather than show whatever its memory held.
    cb->beginPass(this->renderTarget(), Qt::black, { 1.0f, 0 }, rhi->nextResourceUpdateBatch());
    cb->endPass();
  }
  // Otherwise keep showing the previous image.
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::releaseResources()
{
  // Qt's QRhi is going away, for instance because the widget moves to another
  // top-level window. The frame stays, for the next QRhi when the memory
  // allows it, with a copy on the CPU for when it does not; until the next
  // QRhi, frames go through the CPU.
  this->Internals->readBackBeforeRelease(this->Internals->Rhi, this->colorTexture());
  this->Internals->releaseQtResources();
  this->Internals->Rhi = nullptr;
  this->Internals->TryGPU = true;
}
#else
//------------------------------------------------------------------------------
bool QVTKWebGPUWidget::keepFrame()
{
  return this->Internals->keepFrame(this->RenderWindow, this->effectiveDevicePixelRatio());
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::paintEvent(QPaintEvent* event)
{
  if (this->InPaint)
  {
    return;
  }

  this->renderForPaint();

  QPainter painter(this);
  const QImage& image = this->Internals->Image;
  if (image.isNull())
  {
    painter.fillRect(event->rect(), Qt::black);
  }
  else
  {
    // An image of an older size, kept because rendering is disabled, is
    // stretched over the widget.
    painter.drawImage(QRectF(this->rect()), image);
  }
}
#endif

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::resizeEvent(QResizeEvent* event)
{
  // Resize the render window first: a QRhiWidget paints right away on a resize,
  // as QOpenGLWidget does after calling resizeGL().
  this->updateSize();
  this->Superclass::resizeEvent(event);
}

//------------------------------------------------------------------------------
bool QVTKWebGPUWidget::event(QEvent* evt)
{
  switch (evt->type())
  {
    case QEvent::ScreenChangeInternal:
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    case QEvent::DevicePixelRatioChange:
#endif
      // A new device pixel ratio changes the render window size.
      this->updateSize();
      this->update();
      break;
    default:
      break;
  }

  // Check if InteractorAdapter is valid before using it. During destruction,
  // Qt can send events (like ChildRemoved) after the adapter has been deleted.
  if (this->InteractorAdapter && this->RenderWindow)
  {
    // Get the interactor and check if it's valid before processing the event.
    // During widget destruction, the interactor may be null even though
    // InteractorAdapter hasn't been fully destroyed yet.
    vtkRenderWindowInteractor* iren = this->RenderWindow->GetInteractor();
    if (iren && this->InteractorAdapter->ProcessEvent(evt, iren))
    {
      // QWidget ignores touch events, with Qt 5 as with Qt 6, and Qt stops
      // sending the rest of a touch sequence when its start is ignored.
      const QEvent::Type type = evt->type();
      if (type == QEvent::TouchBegin || type == QEvent::TouchUpdate || type == QEvent::TouchEnd)
      {
        return true;
      }
    }
  }
  // Events that VTK handled go on to QWidget too, as with
  // QVTKOpenGLNativeWidget, so that Tab moves the focus, the context menu
  // policy applies, and the event handlers of a subclass run.
  return this->Superclass::event(evt);
}

VTK_ABI_NAMESPACE_END
