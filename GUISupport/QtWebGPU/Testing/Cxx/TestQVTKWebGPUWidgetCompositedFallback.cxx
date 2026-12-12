// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests QVTKWebGPUWidget as built without VTK_QTWEBGPU_USE_QRHIWIDGET: a
// QWidget that paints each image read back from the GPU. It is composited like
// any other widget inside a QMainWindow with a dock widget: it makes no widget
// native, a sibling placed over it is drawn over it, and a new render shows up
// in the window, as does an image drawn and framed without a render. The image
// Qt shows is the last one rendered, even when the render window was resized or
// finalized since, or the widget was hidden, and not the one of a render for a
// selection. The widget is opaque.
//
// Skipped when the widget is a QRhiWidget.

#include "QVTKWebGPUWidget.h"

#include "vtkTesting.h"

#if !VTK_QTWEBGPU_USE_QRHIWIDGET

#include "vtkActor.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkImageData.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkSelection.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWindowToImageFilter.h"

#include <QApplication>
#include <QDockWidget>
#include <QEventLoop>
#include <QImage>
#include <QMainWindow>
#include <QPalette>
#include <QPixmap>
#include <QTimer>
#include <QVBoxLayout>

#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
void ProcessEventsAndWait(int msec)
{
  QEventLoop loop;
  QTimer::singleShot(msec, &loop, SLOT(quit()));
  loop.exec();
}

QWidget* MakeColoredWidget(const QColor& color, QWidget* parent)
{
  auto* widget = new QWidget(parent);
  QPalette palette = widget->palette();
  palette.setColor(QPalette::Window, color);
  widget->setPalette(palette);
  widget->setAutoFillBackground(true);
  return widget;
}

// Sample the color at a point, given in the logical coordinates of `widget`, of
// a grab of `window`.
bool CheckColor(
  QWidget* window, QWidget* widget, const QPoint& point, const QColor& expected, const char* what)
{
  const QImage image = window->grab().toImage();
  const QPoint inWindow = widget->mapTo(window, point) * image.devicePixelRatio();
  const QColor actual = image.pixelColor(inWindow);
  const int tolerance = 2;
  if (std::abs(actual.red() - expected.red()) > tolerance ||
    std::abs(actual.green() - expected.green()) > tolerance ||
    std::abs(actual.blue() - expected.blue()) > tolerance)
  {
    vtkLog(ERROR, << what << ": expected " << expected.name().toStdString() << ", found "
                  << actual.name().toStdString());
    return false;
  }
  return true;
}

// The color in the middle of the top half of the VTK widget in a grab of
// `window`.
QColor TopColor(QWidget* window, QWidget* widget)
{
  const QImage image = window->grab().toImage();
  const QPoint point(widget->width() / 2, widget->height() / 4);
  return image.pixelColor(widget->mapTo(window, point) * image.devicePixelRatio());
}

// Check the colors in the middle of the top and bottom halves of the VTK widget
// in a grab of `window`.
bool CheckVTKColors(QWidget* window, QVTKWebGPUWidget* widget, const QColor& top,
  const QColor& bottom, const char* what)
{
  const int x = widget->width() / 2;
  return CheckColor(window, widget, QPoint(x, widget->height() / 4), top, what) &&
    CheckColor(window, widget, QPoint(x, 3 * widget->height() / 4), bottom, what);
}
}

int TestQVTKWebGPUWidgetCompositedFallback(int argc, char* argv[])
{
  QApplication app(argc, argv);

  QMainWindow mainWindow;
  mainWindow.setWindowTitle("TestQVTKWebGPUWidgetCompositedFallback");

  auto* central = new QWidget(&mainWindow);
  auto* layout = new QVBoxLayout(central);
  layout->setContentsMargins(0, 0, 0, 0);
  auto* vtkWidget = new QVTKWebGPUWidget(central);
  layout->addWidget(vtkWidget);
  mainWindow.setCentralWidget(central);
  if (std::strcmp(vtkWidget->metaObject()->superClass()->className(), "QWidget") != 0)
  {
    vtkLog(ERROR, << "QVTKWebGPUWidget derives from "
                  << vtkWidget->metaObject()->superClass()->className() << ", not QWidget");
    return EXIT_FAILURE;
  }

  // A sibling of the VTK widget that overlaps it, created after it so that it
  // is stacked above it.
  QWidget* overlay = MakeColoredWidget(Qt::red, central);
  overlay->setGeometry(10, 10, 40, 40);
  overlay->raise();

  auto* dock = new QDockWidget("Dock", &mainWindow);
  dock->setWidget(MakeColoredWidget(Qt::green, dock));
  mainWindow.addDockWidget(Qt::LeftDockWidgetArea, dock);

  // Two colors, one above the other, so that an image turned upside down shows.
  vtkWebGPURenderWindow* renWin = vtkWidget->renderWindow();
  vtkNew<vtkWebGPURenderer> top;
  top->SetViewport(0.0, 0.5, 1.0, 1.0);
  top->SetBackground(0.0, 0.0, 1.0);
  renWin->AddRenderer(top);
  vtkNew<vtkWebGPURenderer> bottom;
  bottom->SetViewport(0.0, 0.0, 1.0, 0.5);
  bottom->SetBackground(1.0, 0.0, 1.0);
  renWin->AddRenderer(bottom);

  mainWindow.resize(400, 300);
  mainWindow.show();
  ProcessEventsAndWait(500);

  // Making a widget native turns its ancestors and siblings native too, which
  // breaks QMainWindow's separators on macOS. None of them may be native.
  for (QWidget* child : mainWindow.findChildren<QWidget*>())
  {
    if (child->testAttribute(Qt::WA_NativeWindow) || child->internalWinId() != 0)
    {
      vtkLog(ERROR, << "Widget " << child->metaObject()->className() << " '"
                    << child->objectName().toStdString() << "' is native");
      return EXIT_FAILURE;
    }
  }

  if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::blue, Qt::magenta, "VTK widget") ||
    !CheckColor(&mainWindow, overlay, overlay->rect().center(), Qt::red, "Overlay sibling"))
  {
    return EXIT_FAILURE;
  }
  if (vtkWidget->isZeroCopy())
  {
    vtkLog(ERROR, << "isZeroCopy() is true for a widget that reads every image back");
    return EXIT_FAILURE;
  }

  // A render of the render window, not requested through Qt, shows up.
  top->SetBackground(1.0, 1.0, 0.0);
  bottom->SetBackground(0.0, 1.0, 1.0);
  renWin->Render();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after Render()"))
  {
    return EXIT_FAILURE;
  }

  // The widget is opaque: drawn into a transparent image, it covers it, though
  // the renderers' background alpha is 0.
  {
    const qreal dpr = vtkWidget->devicePixelRatioF();
    QImage image((QSizeF(vtkWidget->size()) * dpr).toSize(), QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);
    vtkWidget->render(&image);
    const int alpha = image.pixelColor(image.width() / 2, image.height() / 4).alpha();
    if (alpha != 255)
    {
      vtkLog(ERROR, << "The VTK widget drawn into a transparent image has alpha " << alpha);
      return EXIT_FAILURE;
    }
  }

  // An image drawn into the render window and shown with Frame(), with no render
  // around it, as interactor styles draw rubber bands, shows up.
  {
    const int* size = renWin->GetSize();
    // In the middle of the top half; VTK's rows go up.
    const int x = size[0] / 2;
    const int y = 3 * size[1] / 4;
    const int half = 8;
    std::vector<unsigned char> black(
      static_cast<std::size_t>(2 * half + 1) * (2 * half + 1) * 4, 0);
    for (std::size_t alpha = 3; alpha < black.size(); alpha += 4)
    {
      black[alpha] = 255;
    }
    renWin->SetRGBACharPixelData(x - half, y - half, x + half, y + half, black.data(), 0);
    renWin->Frame();
    ProcessEventsAndWait(100);
    if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::black, Qt::cyan,
          "VTK widget after SetRGBACharPixelData() and Frame()"))
    {
      return EXIT_FAILURE;
    }
  }

  // A capture enlarged by vtkWindowToImageFilter renders tiles of the window's
  // size while GetSize() reports the enlarged size. The widget reads each tile
  // as it is, as QVTKOpenGLNativeWidget shows it, then the next render.
  {
    vtkNew<vtkWindowToImageFilter> capture;
    capture->SetInput(renWin);
    capture->SetScale(2);
    capture->Update();
    const int* dimensions = capture->GetOutput()->GetDimensions();
    const int* actualSize = renWin->GetActualSize();
    if (dimensions[0] != 2 * actualSize[0] || dimensions[1] != 2 * actualSize[1])
    {
      vtkLog(ERROR, << "The enlarged capture is " << dimensions[0] << "x" << dimensions[1]);
      return EXIT_FAILURE;
    }
    ProcessEventsAndWait(100);
    if (TopColor(&mainWindow, vtkWidget) == QColor(Qt::black))
    {
      vtkLog(ERROR, << "The VTK widget is black after an enlarged capture.");
      return EXIT_FAILURE;
    }
    renWin->Render();
    ProcessEventsAndWait(100);
    if (!CheckVTKColors(
          &mainWindow, vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after an enlarged capture"))
    {
      return EXIT_FAILURE;
    }
  }

  // The render window follows the widget's size in device pixels.
  mainWindow.resize(500, 350);
  ProcessEventsAndWait(500);
  const double dpr = vtkWidget->effectiveDevicePixelRatio();
  const int* size = renWin->GetSize();
  if (size[0] != static_cast<int>(vtkWidget->width() * dpr) ||
    size[1] != static_cast<int>(vtkWidget->height() * dpr))
  {
    vtkLog(ERROR, << "Render window size " << size[0] << "x" << size[1]
                  << " does not match the widget's " << vtkWidget->width() << "x"
                  << vtkWidget->height() << " at device pixel ratio " << dpr);
    return EXIT_FAILURE;
  }
  if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after resize"))
  {
    return EXIT_FAILURE;
  }

  // With rendering disabled on the interactor, the application renders the
  // render window itself. An image it renders right before the widget is
  // resized still shows up, scaled to the new size.
  vtkWidget->interactor()->EnableRenderOff();
  top->SetBackground(0.0, 1.0, 0.0);
  bottom->SetBackground(1.0, 1.0, 1.0);
  renWin->Render();
  vtkWidget->resize(vtkWidget->width() - 50, vtkWidget->height() - 30);
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(
        &mainWindow, vtkWidget, Qt::green, Qt::white, "VTK widget after Render() and a resize"))
  {
    return EXIT_FAILURE;
  }

  // Enlarged, the render window has the widget's new size, but nothing rendered
  // at that size: its image is still of the old size. A frame without a render,
  // as a rubber band can draw, leaves the widget's image as it is rather than
  // reading past the old image.
  vtkWidget->resize(vtkWidget->width() + 100, vtkWidget->height() + 60);
  renWin->Frame();
  vtkWidget->update();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(
        &mainWindow, vtkWidget, Qt::green, Qt::white, "VTK widget after a resize and Frame()"))
  {
    return EXIT_FAILURE;
  }

  // An image uploaded at the window's size, as SetRGBACharPixelData() can, gives
  // the render window an image of that size, which shows up. Resized back
  // without a render, the window no longer matches that image, and a frame
  // leaves the widget's image as it is.
  {
    const int* size = renWin->GetActualSize();
    std::vector<unsigned char> red(static_cast<std::size_t>(size[0]) * size[1] * 4, 0);
    for (std::size_t pixel = 0; pixel < red.size(); pixel += 4)
    {
      red[pixel] = 255;
      red[pixel + 3] = 255;
    }
    renWin->SetRGBACharPixelData(0, 0, size[0] - 1, size[1] - 1, red.data(), 0);
    renWin->Frame();
    ProcessEventsAndWait(100);
    if (!CheckVTKColors(
          &mainWindow, vtkWidget, Qt::red, Qt::red, "VTK widget after an upload at a new size"))
    {
      return EXIT_FAILURE;
    }
    vtkWidget->resize(vtkWidget->width() - 100, vtkWidget->height() - 60);
    renWin->Frame();
    vtkWidget->update();
    ProcessEventsAndWait(100);
    if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::red, Qt::red,
          "VTK widget after an upload, a resize and Frame()"))
    {
      return EXIT_FAILURE;
    }
  }

  // Once the render window is finalized, the widget keeps showing its last
  // image when Qt paints it again.
  renWin->Finalize();
  vtkWidget->update();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(&mainWindow, vtkWidget, Qt::red, Qt::red, "VTK widget after Finalize()"))
  {
    return EXIT_FAILURE;
  }

  // Rendering again initializes the render window on a new device.
  top->SetBackground(0.0, 0.0, 1.0);
  bottom->SetBackground(1.0, 0.0, 1.0);
  renWin->Render();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(
        &mainWindow, vtkWidget, Qt::blue, Qt::magenta, "VTK widget after Finalize() and Render()"))
  {
    return EXIT_FAILURE;
  }

  // An image rendered while the widget is hidden shows up once it is shown.
  vtkWidget->hide();
  top->SetBackground(1.0, 1.0, 0.0);
  bottom->SetBackground(0.0, 1.0, 1.0);
  renWin->Render();
  vtkWidget->show();
  ProcessEventsAndWait(200);
  if (!CheckVTKColors(
        &mainWindow, vtkWidget, Qt::yellow, Qt::cyan, "VTK widget rendered while hidden"))
  {
    return EXIT_FAILURE;
  }

  // A point selection renders the scene again with the selector set, drawing
  // only what can be picked. That render is not shown: a sphere that cannot be
  // picked stays visible.
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1.0, 0.0, 0.0);
  actor->PickableOff();
  top->AddActor(actor);
  top->ResetCamera();
  renWin->Render();
  ProcessEventsAndWait(100);
  const QColor sphereColor = TopColor(&mainWindow, vtkWidget);
  if (sphereColor == QColor(Qt::yellow))
  {
    vtkLog(ERROR, << "The sphere does not show.");
    return EXIT_FAILURE;
  }
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(top);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  const int* size2 = renWin->GetSize();
  selector->SetArea(0, 0, size2[0] - 1, size2[1] - 1);
  vtkSmartPointer<vtkSelection> selection;
  selection.TakeReference(selector->Select());
  ProcessEventsAndWait(100);
  vtkWidget->update();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(
        &mainWindow, vtkWidget, sphereColor, Qt::cyan, "VTK widget after a selection"))
  {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}

#else

#include <iostream>

int TestQVTKWebGPUWidgetCompositedFallback(int, char*[])
{
  std::cout << "QVTKWebGPUWidget is a QRhiWidget in this build.\n";
  return VTK_SKIP_RETURN_CODE;
}

#endif
