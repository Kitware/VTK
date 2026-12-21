// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests that events VTK handles in QVTKWebGPUWidget still reach QWidget: Tab moves the focus, the
// context menu policy applies, and a subclass's event handlers run. Touch events, which QWidget
// ignores, stay accepted, or Qt would not send the rest of a touch sequence.

#include "QVTKWebGPUWidget.h"

#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkRenderer.h"
#include "vtkWebGPURenderWindow.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QTimer>
#include <QTouchEvent>
#include <QWidget>

namespace
{
class TestWidget : public QVTKWebGPUWidget
{
public:
  using QVTKWebGPUWidget::QVTKWebGPUWidget;
  int MousePresses = 0;

protected:
  void mousePressEvent(QMouseEvent* event) override
  {
    ++this->MousePresses;
    QVTKWebGPUWidget::mousePressEvent(event);
  }
};

void SendMouseEvent(QWidget* widget, QEvent::Type type, const QPointF& position)
{
  const Qt::MouseButtons buttons = type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  QMouseEvent event(
    type, position, widget->mapToGlobal(position), Qt::LeftButton, buttons, Qt::NoModifier);
#else
  QMouseEvent event(type, position, Qt::LeftButton, buttons, Qt::NoModifier);
#endif
  QApplication::sendEvent(widget, &event);
}

// Whether `widget` accepts a touch event of `type` with one point at `position`.
bool SendTouchEvent(QWidget* widget, QEvent::Type type, const QPointF& position)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  static QPointingDevice device(QStringLiteral("TestQVTKWebGPUWidgetQtEvents"), 1,
    QInputDevice::DeviceType::TouchScreen, QPointingDevice::PointerType::Finger,
    QInputDevice::Capability::Position, 10, 0);
  const QEventPoint::State state = type == QEvent::TouchBegin ? QEventPoint::Pressed
    : type == QEvent::TouchEnd                                ? QEventPoint::Released
                                                              : QEventPoint::Updated;
  const QEventPoint point(0, state, position, widget->mapToGlobal(position));
  QTouchEvent event(type, &device, Qt::NoModifier, { point });
#else
  static QTouchDevice device;
  device.setType(QTouchDevice::TouchScreen);
  device.setCapabilities(QTouchDevice::Position);
  const Qt::TouchPointState state = type == QEvent::TouchBegin ? Qt::TouchPointPressed
    : type == QEvent::TouchEnd                                 ? Qt::TouchPointReleased
                                                               : Qt::TouchPointMoved;
  QTouchEvent::TouchPoint point(0);
  point.setState(state);
  point.setPos(position);
  point.setScreenPos(widget->mapToGlobal(position.toPoint()));
  QTouchEvent event(type, &device, Qt::NoModifier, state, { point });
#endif
  QApplication::sendEvent(widget, &event);
  return event.isAccepted();
}

// The first paint initializes the interactor, which then handles events.
bool WaitForFirstPaint(QVTKWebGPUWidget* widget)
{
  QElapsedTimer timer;
  timer.start();
  while (!widget->interactor()->GetInitialized() && timer.elapsed() < 5000)
  {
    QEventLoop loop;
    QTimer::singleShot(20, &loop, &QEventLoop::quit);
    loop.exec();
  }
  return widget->interactor()->GetInitialized();
}
}

int TestQVTKWebGPUWidgetQtEvents(int argc, char* argv[])
{
  QApplication app(argc, argv);

  QWidget window;
  window.setWindowTitle("TestQVTKWebGPUWidgetQtEvents");
  auto* layout = new QHBoxLayout(&window);
  auto* widget = new TestWidget(&window);
  // The line edit expands; the widget would get no width without a minimum.
  widget->setMinimumSize(200, 200);
  auto* lineEdit = new QLineEdit(&window);
  layout->addWidget(widget);
  layout->addWidget(lineEdit);

  vtkNew<vtkRenderer> renderer;
  widget->renderWindow()->AddRenderer(renderer);
  widget->setCustomDevicePixelRatio(1.0);
  window.resize(400, 200);
  window.show();
  if (!WaitForFirstPaint(widget))
  {
    vtkLog(ERROR, "The widget was not painted.");
    return EXIT_FAILURE;
  }

  int status = EXIT_SUCCESS;

  const QPointF center(widget->width() / 2.0, widget->height() / 2.0);
  SendMouseEvent(widget, QEvent::MouseButtonPress, center);
  SendMouseEvent(widget, QEvent::MouseButtonRelease, center);
  if (widget->MousePresses != 1)
  {
    vtkLog(ERROR, "The subclass saw " << widget->MousePresses << " mouse presses, not 1.");
    status = EXIT_FAILURE;
  }

  int menuRequests = 0;
  widget->setContextMenuPolicy(Qt::CustomContextMenu);
  QObject::connect(widget, &QWidget::customContextMenuRequested,
    [&menuRequests](const QPoint&) { ++menuRequests; });
  QContextMenuEvent menu(
    QContextMenuEvent::Mouse, center.toPoint(), widget->mapToGlobal(center.toPoint()));
  QApplication::sendEvent(widget, &menu);
  if (menuRequests != 1)
  {
    vtkLog(ERROR, "customContextMenuRequested was emitted " << menuRequests << " times, not 1.");
    status = EXIT_FAILURE;
  }

  widget->setFocus(Qt::OtherFocusReason);
  QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
  QApplication::sendEvent(widget, &tab);
  if (window.focusWidget() != lineEdit)
  {
    vtkLog(ERROR, "Tab did not move the focus to the next widget.");
    status = EXIT_FAILURE;
  }

  // Qt delivers touch events only to widgets that accept them.
  widget->setAttribute(Qt::WA_AcceptTouchEvents);
  if (!SendTouchEvent(widget, QEvent::TouchBegin, center) ||
    !SendTouchEvent(widget, QEvent::TouchUpdate, center) ||
    !SendTouchEvent(widget, QEvent::TouchEnd, center))
  {
    vtkLog(ERROR, "The widget did not accept a touch sequence.");
    status = EXIT_FAILURE;
  }

  return status;
}
