// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests that QVTKWebGPUWidget is composited like any other widget inside a
// QMainWindow with a dock widget: it makes no widget native, a sibling placed
// over it is drawn over it, and a new render shows up in the window, as does an
// image drawn and framed without a render. The image Qt shows is the last one
// rendered, even when the render window was resized or finalized since, or the
// widget was hidden, and not the one of a render for a selection. The image is
// opaque.
//
// With `--opengl`, Qt draws the window with OpenGL, so the image goes through
// the CPU; otherwise it is copied on the GPU wherever vtkWebGPUSharedTexture
// supports the device.

#include "QVTKWebGPUWidget.h"

#include "vtkActor.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkSelection.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUSharedTexture.h"

#include <QApplication>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QMainWindow>
#include <QPalette>
#include <QPixmap>
#include <QTimer>
#include <QVBoxLayout>
#include <rhi/qrhi.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
void ProcessEventsAndWait(int msec)
{
  QEventLoop loop;
  QTimer::singleShot(msec, &loop, SLOT(quit()));
  loop.exec();
}

// Counts the paints of the widget, and reads back the texture that Qt
// composites, as it is, without painting.
class TestWidget : public QVTKWebGPUWidget
{
public:
  using QVTKWebGPUWidget::QVTKWebGPUWidget;

  int Paints = 0;

  QImage displayedImage() const
  {
    QRhi* rhi = this->rhi();
    QRhiTexture* texture = this->colorTexture();
    QRhiCommandBuffer* cb = nullptr;
    if (rhi == nullptr || texture == nullptr ||
      rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess)
    {
      return QImage();
    }
    QRhiReadbackResult result;
    QRhiResourceUpdateBatch* batch = rhi->nextResourceUpdateBatch();
    batch->readBackTexture(QRhiReadbackDescription(texture), &result);
    cb->resourceUpdate(batch);
    rhi->endOffscreenFrame();
    if (result.format != QRhiTexture::RGBA8)
    {
      return QImage();
    }
    const QSize size = result.pixelSize;
    QImage image(size, QImage::Format_RGBA8888);
    const auto* pixels = reinterpret_cast<const uchar*>(result.data.constData());
    const qsizetype rowBytes = static_cast<qsizetype>(size.width()) * 4;
    for (int row = 0; row < size.height(); ++row)
    {
      // OpenGL puts the bottom row first.
      const int sourceRow = rhi->isYUpInFramebuffer() ? size.height() - 1 - row : row;
      std::memcpy(image.scanLine(row), pixels + sourceRow * rowBytes, rowBytes);
    }
    return image;
  }

protected:
  void render(QRhiCommandBuffer* cb) override
  {
    ++this->Paints;
    this->QVTKWebGPUWidget::render(cb);
  }
};

// Process events until Qt paints the widget again.
bool WaitForPaint(TestWidget* widget, int paintsBefore, const char* what)
{
  QElapsedTimer timer;
  timer.start();
  while (widget->Paints == paintsBefore && timer.elapsed() < 5000)
  {
    ProcessEventsAndWait(20);
  }
  if (widget->Paints == paintsBefore)
  {
    vtkLog(ERROR, << what << ": Qt did not paint the widget.");
    return false;
  }
  return true;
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

// Check the opaque colors in the middle of the top and bottom halves of `image`.
bool CheckTopAndBottom(
  const QImage& image, const QColor& top, const QColor& bottom, const std::string& what)
{
  if (image.isNull())
  {
    vtkLog(ERROR, << what << ": no image.");
    return false;
  }
  const int x = image.width() / 2;
  for (const int y : { image.height() / 4, 3 * image.height() / 4 })
  {
    const int alpha = image.pixelColor(x, y).alpha();
    if (alpha != 255)
    {
      vtkLog(ERROR, << what << ": alpha " << alpha << " in an opaque image.");
      return false;
    }
  }
  return CheckColor(image.pixelColor(x, image.height() / 4), top, what.c_str()) &&
    CheckColor(image.pixelColor(x, 3 * image.height() / 4), bottom, what.c_str());
}

// Check the colors in the middle of the top and bottom halves of the image that
// the VTK widget handed to Qt, then of the image of a new paint.
bool CheckVTKColors(TestWidget* widget, const QColor& top, const QColor& bottom, const char* what)
{
  return CheckTopAndBottom(widget->displayedImage(), top, bottom, std::string(what)) &&
    CheckTopAndBottom(
      widget->grabFramebuffer(), top, bottom, std::string(what) + ", painted again");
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
  auto* vtkWidget = new TestWidget(central);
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

  // A render of the render window, not requested through Qt, makes Qt paint
  // the widget, which shows the new image.
  top->SetBackground(1.0, 1.0, 0.0);
  bottom->SetBackground(0.0, 1.0, 1.0);
  int paints = vtkWidget->Paints;
  renWin->Render();
  if (!WaitForPaint(vtkWidget, paints, "Render()") ||
    !CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after Render()"))
  {
    return EXIT_FAILURE;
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
    paints = vtkWidget->Paints;
    renWin->SetRGBACharPixelData(x - half, y - half, x + half, y + half, black.data(), 0);
    renWin->Frame();
    if (!WaitForPaint(vtkWidget, paints, "Frame()") ||
      !CheckVTKColors(
        vtkWidget, Qt::black, Qt::cyan, "VTK widget after SetRGBACharPixelData() and Frame()"))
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
  if (!CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after resize"))
  {
    return EXIT_FAILURE;
  }

  // Once the render window is finalized, the widget keeps showing its last
  // image when Qt paints it again.
  renWin->Finalize();
  paints = vtkWidget->Paints;
  vtkWidget->update();
  if (!WaitForPaint(vtkWidget, paints, "Finalize()") ||
    !CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget after Finalize()"))
  {
    return EXIT_FAILURE;
  }

  // Rendering again initializes the render window on a new device, which the
  // widget shares the image with as it did with the first one.
  top->SetBackground(0.0, 0.0, 1.0);
  bottom->SetBackground(1.0, 0.0, 1.0);
  paints = vtkWidget->Paints;
  renWin->Render();
  if (!WaitForPaint(vtkWidget, paints, "Render() after Finalize()") ||
    !CheckVTKColors(vtkWidget, Qt::blue, Qt::magenta, "VTK widget after Finalize() and Render()"))
  {
    return EXIT_FAILURE;
  }
  if (vtkWidget->isZeroCopy() != expectZeroCopy)
  {
    vtkLog(ERROR, << "After Finalize(), the image was " << (vtkWidget->isZeroCopy() ? "" : "not ")
                  << "copied on the GPU.");
    return EXIT_FAILURE;
  }

  // With rendering disabled on the interactor, the application renders the
  // render window itself. An image it renders right before the widget is
  // resized, which Qt has not painted yet, still shows up, scaled to the new
  // size. The widget is resized directly, so that it paints at once, while a
  // resize of the window reaches it only once events are processed.
  vtkWidget->interactor()->EnableRenderOff();
  top->SetBackground(0.0, 1.0, 0.0);
  bottom->SetBackground(1.0, 1.0, 1.0);
  paints = vtkWidget->Paints;
  renWin->Render();
  vtkWidget->resize(vtkWidget->width() - 50, vtkWidget->height() - 30);
  if (renWin->GetSize()[0] != static_cast<int>(vtkWidget->width() * dpr))
  {
    vtkLog(ERROR, << "The render window was not resized with the widget.");
    return EXIT_FAILURE;
  }
  if (!WaitForPaint(vtkWidget, paints, "Render() before a resize") ||
    !CheckVTKColors(vtkWidget, Qt::green, Qt::white, "VTK widget after Render() and a resize"))
  {
    return EXIT_FAILURE;
  }

  // An image rendered while the widget is hidden shows up once it is shown.
  vtkWidget->hide();
  top->SetBackground(1.0, 1.0, 0.0);
  bottom->SetBackground(0.0, 1.0, 1.0);
  renWin->Render();
  paints = vtkWidget->Paints;
  vtkWidget->show();
  if (!WaitForPaint(vtkWidget, paints, "show()") ||
    !CheckVTKColors(vtkWidget, Qt::yellow, Qt::cyan, "VTK widget rendered while hidden"))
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
  paints = vtkWidget->Paints;
  renWin->Render();
  if (!WaitForPaint(vtkWidget, paints, "Render() with a sphere"))
  {
    return EXIT_FAILURE;
  }
  const QImage withSphere = vtkWidget->displayedImage();
  const QColor sphereColor = withSphere.pixelColor(withSphere.width() / 2, withSphere.height() / 4);
  if (sphereColor == QColor(Qt::yellow))
  {
    vtkLog(ERROR, << "The sphere does not show.");
    return EXIT_FAILURE;
  }
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(top);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  const int* windowSize = renWin->GetSize();
  selector->SetArea(0, 0, windowSize[0] - 1, windowSize[1] - 1);
  vtkSmartPointer<vtkSelection> selection;
  selection.TakeReference(selector->Select());
  paints = vtkWidget->Paints;
  vtkWidget->update();
  if (!WaitForPaint(vtkWidget, paints, "update() after a selection") ||
    !CheckVTKColors(vtkWidget, sphereColor, Qt::cyan, "VTK widget after a selection"))
  {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
