// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests that a render before QVTKWebGPUWidget is shown keeps the render window's attachments.

#include "QVTKWebGPUWidget.h"

#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkRenderer.h"
#include "vtkTesting.h"
#include "vtkWebGPURenderWindow.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>

#include <iostream>

namespace
{
// Counts the widget's paints. A QRhiWidget may receive paint events without rendering, for
// instance when Qt cannot initialize its QRhi, so count renders there.
class TestWidget : public QVTKWebGPUWidget
{
public:
  using QVTKWebGPUWidget::QVTKWebGPUWidget;
  int Paints = 0;

protected:
#if VTK_QTWEBGPU_USE_QRHIWIDGET
  void render(QRhiCommandBuffer* cb) override
  {
    QVTKWebGPUWidget::render(cb);
    ++this->Paints;
  }
#else
  void paintEvent(QPaintEvent* event) override
  {
    QVTKWebGPUWidget::paintEvent(event);
    ++this->Paints;
  }
#endif
};
}

int TestQVTKWebGPUWidgetRenderBeforeShow(int argc, char* argv[])
{
  QApplication app(argc, argv);

  TestWidget widget;
  widget.setWindowTitle("TestQVTKWebGPUWidgetRenderBeforeShow");
  widget.resize(300, 300);
  // Sizes the render window from the widget, so that showing it changes nothing.
  widget.setCustomDevicePixelRatio(1.0);

  vtkWebGPURenderWindow* renderWindow = widget.renderWindow();
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.2, 0.4, 0.6);
  renderWindow->AddRenderer(renderer);

  // An application may render before the widget is shown, which initializes the render window.
  renderWindow->Render();
  WGPUTexture colorTexture = renderWindow->GetOffscreenColorAttachmentTexture();
  if (colorTexture == nullptr)
  {
    std::cout << "The render window has no WebGPU device here.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  // The render initialized the interactor too, so wait for the widget's first paint itself.
  widget.show();
  QElapsedTimer timer;
  timer.start();
  while (widget.Paints == 0 && timer.elapsed() < 5000)
  {
    QEventLoop loop;
    QTimer::singleShot(20, &loop, &QEventLoop::quit);
    loop.exec();
  }
  if (widget.Paints == 0)
  {
    vtkLog(ERROR, "Qt did not paint the widget; its graphics API may be unavailable here.");
    return EXIT_FAILURE;
  }

  const int* size = renderWindow->GetActualSize();
  if (size[0] != 300 || size[1] != 300)
  {
    vtkLog(ERROR, "The render window is " << size[0] << "x" << size[1] << ", not 300x300.");
    return EXIT_FAILURE;
  }
  // The size did not change, so a new color attachment means the render window was initialized
  // again when the widget was first painted, without releasing the first one.
  if (renderWindow->GetOffscreenColorAttachmentTexture() != colorTexture)
  {
    vtkLog(ERROR, "Showing the widget initialized the render window again.");
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
