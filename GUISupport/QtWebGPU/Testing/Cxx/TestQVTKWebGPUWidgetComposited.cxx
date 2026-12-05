// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests that QVTKWebGPUWidget is composited like any other widget inside a
// QMainWindow with a dock widget: it makes no widget native, a sibling placed
// over it is drawn over it, and a new render shows up in the window.
//
// With `--opengl`, Qt draws the window with OpenGL, so the image goes through
// the CPU; otherwise it is copied on the GPU wherever vtkWebGPUSharedTexture
// supports the device.

#include "QVTKWebGPUWidget.h"

#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUSharedTexture.h"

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

bool CheckColor(const QColor& actual, const QColor& expected, const char* what)
{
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

// Check the color at a point, in the logical coordinates of `widget`, of a grab
// of `window`. A grab leaves QRhiWidget content out, so use it for the other
// widgets only.
bool CheckWidgetColor(
  QWidget* window, QWidget* widget, const QPoint& point, const QColor& expected, const char* what)
{
  const QImage image = window->grab().toImage();
  const QPoint inWindow = widget->mapTo(window, point) * image.devicePixelRatio();
  return CheckColor(image.pixelColor(inWindow), expected, what);
}

// Check the colors in the middle of the top and bottom halves of the image that
// the VTK widget hands to Qt.
bool CheckVTKColors(
  QVTKWebGPUWidget* widget, const QColor& top, const QColor& bottom, const char* what)
{
  const QImage image = widget->grabFramebuffer();
  const int x = image.width() / 2;
  return CheckColor(image.pixelColor(x, image.height() / 4), top, what) &&
    CheckColor(image.pixelColor(x, 3 * image.height() / 4), bottom, what);
}
}

int TestQVTKWebGPUWidgetComposited(int argc, char* argv[])
{
  bool useOpenGL = false;
  for (int i = 1; i < argc; ++i)
  {
    useOpenGL = useOpenGL || std::strcmp(argv[i], "--opengl") == 0;
  }

  QApplication app(argc, argv);

  QMainWindow mainWindow;
  mainWindow.setWindowTitle("TestQVTKWebGPUWidgetComposited");

  auto* central = new QWidget(&mainWindow);
  auto* layout = new QVBoxLayout(central);
  layout->setContentsMargins(0, 0, 0, 0);
  auto* vtkWidget = new QVTKWebGPUWidget(central);
  if (useOpenGL)
  {
    vtkWidget->setApi(QRhiWidget::Api::OpenGL);
  }
  layout->addWidget(vtkWidget);
  mainWindow.setCentralWidget(central);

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

  if (!CheckVTKColors(vtkWidget, Qt::blue, Qt::magenta, "VTK widget") ||
    !CheckWidgetColor(&mainWindow, overlay, overlay->rect().center(), Qt::red, "Overlay sibling"))
  {
    return EXIT_FAILURE;
  }

  // The image takes the path the device and Qt's graphics API allow.
  const bool expectZeroCopy = !useOpenGL && vtkWebGPUSharedTexture::IsIOSurfaceSupported(renWin);
  if (vtkWidget->isZeroCopy() != expectZeroCopy)
  {
    vtkLog(ERROR, << "The image was " << (vtkWidget->isZeroCopy() ? "" : "not ")
                  << "copied on the GPU.");
    return EXIT_FAILURE;
  }
  vtkLog(INFO, << "Image copied " << (expectZeroCopy ? "on the GPU" : "through the CPU") << '.');

  // A render of the render window, not requested through Qt, shows up.
  top->SetBackground(1.0, 1.0, 0.0);
  bottom->SetBackground(0.0, 1.0, 1.0);
  renWin->Render();
  ProcessEventsAndWait(100);
  if (!CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after Render()"))
  {
    return EXIT_FAILURE;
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
  if (!CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after resize"))
  {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
