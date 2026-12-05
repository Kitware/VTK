// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "QVTKWebGPUWidget.h"

#include <QEvent>
#include <QImage>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QtDebug>
#include <rhi/qrhi.h>

#ifdef __APPLE__
#include "QVTKWebGPUMetalTexture.h"
#include <rhi/qrhi_platform.h>
#endif

#include "QVTKInteractor.h"
#include "QVTKInteractorAdapter.h"
#include "vtkCommand.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"

#include <cstring>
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

//------------------------------------------------------------------------------
struct QVTKWebGPUWidget::QVTKInternals
{
  // Size of the last image the render window rendered, in pixels.
  QSize RenderedSize;
  bool HasImage = false;
  // The color texture was created in this paint and holds nothing yet.
  bool TextureIsNew = false;
  bool ZeroCopy = false;

#ifdef __APPLE__
  // Off for good once the IOSurface cannot be set up, so that it is not retried every frame.
  bool TryMetal = true;
  QVTKWebGPUMetalTexture Metal;
  std::unique_ptr<QRhiTexture> MetalRhiTexture;
#endif

  void releaseGPUCopy()
  {
#ifdef __APPLE__
    this->MetalRhiTexture.reset();
    this->Metal.release();
#endif
  }

  // Copy the image into `target` on the GPU. Returns false when that is not possible.
  bool copyOnGPU(QRhi* rhi, vtkWebGPURenderWindow* renderWindow, QRhiTexture* target,
    QRhiResourceUpdateBatch* batch)
  {
#ifdef __APPLE__
    if (!this->TryMetal || rhi->backend() != QRhi::Metal ||
      !vtkWebGPUSharedTexture::IsIOSurfaceSupported(renderWindow))
    {
      return false;
    }
    const QSize size = this->RenderedSize;
    if (!this->MetalRhiTexture || this->Metal.width() != size.width() ||
      this->Metal.height() != size.height())
    {
      this->releaseGPUCopy();
      const auto* handles = static_cast<const QRhiMetalNativeHandles*>(rhi->nativeHandles());
      if (handles == nullptr ||
        !this->Metal.create(handles->dev, renderWindow, size.width(), size.height()))
      {
        qWarning() << "QVTKWebGPUWidget: cannot share an IOSurface with Qt; reading every frame "
                      "back to the CPU instead.";
        this->TryMetal = false;
        this->releaseGPUCopy();
        return false;
      }
      this->MetalRhiTexture.reset(
        rhi->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::UsedAsTransferSource));
      if (!this->MetalRhiTexture->createFrom(
            { static_cast<quint64>(reinterpret_cast<quintptr>(this->Metal.metalTexture())), 0 }))
      {
        qWarning() << "QVTKWebGPUWidget: Qt cannot use the IOSurface's Metal texture; reading "
                      "every frame back to the CPU instead.";
        this->TryMetal = false;
        this->releaseGPUCopy();
        return false;
      }
    }
    if (!this->Metal.copyFromRenderWindow())
    {
      // The render window's device changed since the import, for instance because it was
      // finalized and initialized again. Import again next frame.
      this->releaseGPUCopy();
      return false;
    }
    batch->copyTexture(target, this->MetalRhiTexture.get());
    return true;
#else
    (void)rhi;
    (void)renderWindow;
    (void)target;
    (void)batch;
    return false;
#endif
  }

  // Read the image back and upload it to `target`.
  bool copyThroughCPU(QRhi* rhi, vtkWebGPURenderWindow* renderWindow, QRhiTexture* target,
    QRhiResourceUpdateBatch* batch)
  {
    const int width = this->RenderedSize.width();
    const int height = this->RenderedSize.height();
    // Rows come back bottom to top, as VTK orders them.
    unsigned char* pixels =
      renderWindow->GetRGBACharPixelData(0, 0, width - 1, height - 1, /*front=*/1);
    if (pixels == nullptr)
    {
      return false;
    }
    // A texture that OpenGL renders into has its bottom row first, as VTK's pixels do. The
    // other APIs put the top row first.
    const bool bottomRowFirst = rhi->isYUpInFramebuffer();
    QImage image(width, height, QImage::Format_RGBA8888);
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height; ++row)
    {
      std::memcpy(
        image.scanLine(bottomRowFirst ? row : height - 1 - row), pixels + row * rowBytes, rowBytes);
    }
    delete[] pixels;
    batch->uploadTexture(target, image);
    return true;
  }
};

//------------------------------------------------------------------------------
QVTKWebGPUWidget::QVTKWebGPUWidget(QWidget* parentWdg, Qt::WindowFlags f)
  : Superclass(parentWdg, f)
  , DefaultCursor(QCursor(Qt::ArrowCursor))
  , Internals(std::make_unique<QVTKInternals>())
{
  EnsureWebGPUObjectFactoryPreference();

  // default to strong focus
  this->setFocusPolicy(Qt::StrongFocus);
  this->setMouseTracking(true);

  // Create the render window. It renders into its offscreen color attachment
  // only, so it needs no window or surface of its own; the widget hands the
  // image in that attachment to Qt.
  this->RenderWindow = vtkSmartPointer<vtkWebGPURenderWindow>::New();
  this->RenderWindow->SetShowWindow(false);
  this->RenderWindow->SetUseOffScreenBuffers(true);
  // Lets the device share textures with Qt where the platform allows it.
  vtkWebGPUSharedTexture::RequestFeatures(this->RenderWindow->GetWGPUConfiguration());
  this->EndEventObserverId = this->RenderWindow->AddObserver(
    vtkCommand::EndEvent, this, &QVTKWebGPUWidget::renderWindowEnded);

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

  // The shared texture lives on the render window's device.
  this->Internals->releaseGPUCopy();

  if (this->RenderWindow)
  {
    this->RenderWindow->RemoveObserver(this->EndEventObserverId);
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
  return this->Internals->ZeroCopy;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::initializeWebGPU()
{
  if (this->Initialized || !this->RenderWindow)
  {
    return;
  }

  this->updateSize();
  this->RenderWindow->Initialize();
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

  // The image no longer matches the widget; render a new one in render().
  this->DoRenderInPaint = true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::renderWindowEnded(vtkObject*, unsigned long, void*)
{
  // A render into the back buffer that is not swapped, as the hardware selector
  // does, is not meant to be seen.
  if (this->RenderWindow->GetDoubleBuffer() && !this->RenderWindow->GetSwapBuffers())
  {
    return;
  }

  auto& internals = *this->Internals;
  const int* size = this->RenderWindow->GetSize();
  internals.RenderedSize = QSize(size[0], size[1]);
  internals.HasImage = true;
  // Qt's texture takes the size of the image, which is copied into it as is.
  // When the widget's size differs, because rendering is disabled after a
  // resize or a custom device pixel ratio is set, Qt scales the texture.
  if (this->fixedColorBufferSize() != internals.RenderedSize)
  {
    this->setFixedColorBufferSize(internals.RenderedSize);
  }
  this->DoRenderInPaint = false;
  if (!this->InPaint)
  {
    this->update();
  }
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::initialize(QRhiCommandBuffer*)
{
  this->Internals->TextureIsNew = true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::render(QRhiCommandBuffer* cb)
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

  auto& internals = *this->Internals;
  const bool textureIsNew = internals.TextureIsNew;
  internals.TextureIsNew = false;

  QRhi* rhi = this->rhi();
  QRhiTexture* target = this->colorTexture();
  QRhiResourceUpdateBatch* batch = rhi->nextResourceUpdateBatch();
  const int* size = this->RenderWindow->GetSize();
  // The color attachment holds the last image only until the render window is
  // resized; the texture takes the image's size at the next paint.
  const bool canCopy = internals.HasImage && target != nullptr &&
    target->pixelSize() == internals.RenderedSize &&
    QSize(size[0], size[1]) == internals.RenderedSize;
  if (canCopy)
  {
    internals.ZeroCopy = internals.copyOnGPU(rhi, this->RenderWindow, target, batch);
    if (internals.ZeroCopy || internals.copyThroughCPU(rhi, this->RenderWindow, target, batch))
    {
      cb->resourceUpdate(batch);
      return;
    }
  }

  if (textureIsNew)
  {
    // Clear a new texture rather than show whatever its memory held.
    cb->beginPass(this->renderTarget(), Qt::black, { 1.0f, 0 }, batch);
    cb->endPass();
  }
  else
  {
    // Keep showing the previous image.
    batch->release();
  }
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::releaseResources()
{
  // Qt's QRhi is going away, for instance because the widget moves to another
  // top-level window.
  this->Internals->releaseGPUCopy();
#ifdef __APPLE__
  this->Internals->TryMetal = true;
#endif
}

//------------------------------------------------------------------------------
void QVTKWebGPUWidget::resizeEvent(QResizeEvent* event)
{
  this->Superclass::resizeEvent(event);
  this->updateSize();
}

//------------------------------------------------------------------------------
bool QVTKWebGPUWidget::event(QEvent* evt)
{
  switch (evt->type())
  {
    case QEvent::ScreenChangeInternal:
    case QEvent::DevicePixelRatioChange:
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
      return true;
    }
  }
  return this->Superclass::event(evt);
}

VTK_ABI_NAMESPACE_END
