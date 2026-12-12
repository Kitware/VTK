// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class QVTKWebGPUWidget
 * @brief Qt widget to house a vtkWebGPURenderWindow in a Qt application.
 *
 * QVTKWebGPUWidget shows a vtkWebGPURenderWindow inside a Qt widget hierarchy.
 * The render window draws off screen, with no window or WebGPU surface of its
 * own. After each render the widget hands the image to Qt, which composites it
 * with the rest of the window, as QVTKOpenGLNativeWidget's framebuffer is.
 *
 * The widget is therefore never a native window. It does not turn its parent
 * or sibling widgets into native windows, so it can be used in a QMainWindow
 * with dock widgets, a QScrollArea or a QMdiArea; sibling widgets placed on top
 * of it are drawn on top of it; and events reach it through the regular QWidget
 * event path, so event filters, context menus and focus handling work as for
 * any other widget.
 *
 * The widget's base class depends on how VTK was built, which
 * `VTK_QTWEBGPU_USE_QRHIWIDGET` in vtkGUISupportQtWebGPUConfigure.h records as
 * 1 or 0:
 *
 * - With Qt 6.7 or newer, by default, it is a QRhiWidget (QVTKWebGPUWidgetBase
 *   is QRhiWidget), on every platform. Like every QRhiWidget, it makes Qt draw
 *   its top-level window with one graphics API, by default Metal on macOS,
 *   Direct3D 11 on Windows and OpenGL elsewhere. When VTK runs on Dawn (built
 *   with `VTK_USE_DAWN_WEBGPU`), the image is copied on the GPU into memory that
 *   Qt reads directly, with each platform's default API: an IOSurface with
 *   Metal, a shared Direct3D texture with Direct3D 11, and Vulkan memory
 *   imported into OpenGL on Linux (which needs `GL_EXT_memory_object_fd` and
 *   `GL_EXT_semaphore_fd`, and Qt and Dawn on the same GPU); see
 *   vtkWebGPUSharedTexture. With any other API, and whenever that is not
 *   possible, the image is read back to the CPU and uploaded to Qt. A window
 *   that also holds an OpenGL widget, such as QVTKOpenGLNativeWidget, must use
 *   OpenGL for this widget too: call `setApi(QRhiWidget::Api::OpenGL)`.
 * - With an older Qt, or when VTK is built with `VTK_QTWEBGPU_USE_QRHIWIDGET`
 *   off, it is a QWidget (QVTKWebGPUWidgetBase is QWidget) that reads every
 *   image back to the CPU and paints it.
 *
 * Both have the API below. An application that calls QRhiWidget's own methods
 * must check `#if VTK_QTWEBGPU_USE_QRHIWIDGET` first. `isZeroCopy()` tells whether
 * the last frame reached Qt without going through the CPU.
 *
 * As with QVTKOpenGLNativeWidget, the widget renders the render window itself
 * only when it needs an image of a new size, for instance after a resize. To
 * update the image after changing the scene, call `Render()` on the render
 * window or the interactor; the widget picks up the new image and repaints.
 *
 * A typical usage for QVTKWebGPUWidget is as follows:
 * @code{.cpp}
 *
 *  QPointer<QVTKWebGPUWidget> widget = new QVTKWebGPUWidget(...);
 *
 *  // Get the render window and add renderers, actors, etc.
 *  vtkWebGPURenderWindow* renWin = widget->renderWindow();
 *  vtkNew<vtkRenderer> renderer;
 *  renWin->AddRenderer(renderer);
 *
 * @endcode
 *
 * The widget sets the render window to render off screen (`ShowWindow` off,
 * `UseOffScreenBuffers` on). Leave both as they are and do not give the render
 * window a custom surface descriptor, or it creates a window or surface of its
 * own.
 *
 * @sa vtkWebGPURenderWindow vtkWebGPUSharedTexture QVTKOpenGLNativeWidget
 */

#ifndef QVTKWebGPUWidget_h
#define QVTKWebGPUWidget_h

#include "vtkGUISupportQtWebGPUConfigure.h" // for VTK_QTWEBGPU_USE_QRHIWIDGET

#if VTK_QTWEBGPU_USE_QRHIWIDGET
#include <QRhiWidget>
#else
#include <QWidget>
#endif
#include <memory> // for std::unique_ptr

#include "QVTKInteractor.h"              // needed for QVTKInteractor
#include "vtkGUISupportQtWebGPUModule.h" // for export macro
#include "vtkSmartPointer.h"             // needed for vtkSmartPointer

VTK_ABI_NAMESPACE_BEGIN
class QVTKInteractor;
class QVTKInteractorAdapter;
class vtkObject;
class vtkWebGPURenderWindow;

/**
 * The base class of QVTKWebGPUWidget: QRhiWidget when VTK is built with
 * `VTK_QTWEBGPU_USE_QRHIWIDGET`, QWidget otherwise.
 */
#if VTK_QTWEBGPU_USE_QRHIWIDGET
using QVTKWebGPUWidgetBase = QRhiWidget;
#else
using QVTKWebGPUWidgetBase = QWidget;
#endif

class VTKGUISUPPORTQTWEBGPU_EXPORT QVTKWebGPUWidget : public QVTKWebGPUWidgetBase
{
  Q_OBJECT
  typedef QVTKWebGPUWidgetBase Superclass;

public:
  QVTKWebGPUWidget(QWidget* parent = nullptr, Qt::WindowFlags f = Qt::WindowFlags());
  ~QVTKWebGPUWidget() override;

  /**
   * Returns the render window that is being shown in this widget.
   */
  vtkWebGPURenderWindow* renderWindow() const;

  /**
   * Get the QVTKInteractor that was either created by default or set by the user.
   */
  QVTKInteractor* interactor() const;

  ///@{
  /**
   * Enable or disable support for HiDPI displays. When enabled, this enabled
   * DPI scaling i.e. `vtkWindow::SetDPI` will be called with a DPI value scaled
   * by the device pixel ratio every time the widget is resized. The unscaled
   * DPI value can be specified by using `setUnscaledDPI`.
   */
  void setEnableHiDPI(bool enable);
  bool enableHiDPI() const { return this->EnableHiDPI; }
  ///@}

  ///@{
  /**
   * Set/Get unscaled DPI value. Defaults to 72, which is also the default value
   * in vtkWindow.
   */
  void setUnscaledDPI(int dpi);
  int unscaledDPI() const { return this->UnscaledDPI; }
  ///@}

  ///@{
  /**
   * Set/Get a custom device pixel ratio to use to map Qt sizes to VTK (or
   * WebGPU) sizes. Thus, when the QWidget is resized, it called
   * `vtkRenderWindow::SetSize` on the internal vtkRenderWindow after
   * multiplying the QWidget's size by this scale factor.
   *
   * By default, this is set to 0. Which means that `devicePixelRatio` obtained
   * from Qt will be used. Set this to a number greater than 0 to override this
   * behaviour and use the custom scale factor instead.
   *
   * `effectiveDevicePixelRatio` can be used to obtain the device-pixel-ratio
   * that will be used given the value for customDevicePixelRatio.
   */
  void setCustomDevicePixelRatio(double cdpr);
  double customDevicePixelRatio() const { return this->CustomDevicePixelRatio; }
  double effectiveDevicePixelRatio() const;
  ///@}

  ///@{
  /**
   * Set/get the default cursor to use for this widget.
   */
  void setDefaultCursor(const QCursor& cursor);
  const QCursor& defaultCursor() const { return this->DefaultCursor; }
  ///@}

  /**
   * Whether the last frame reached Qt through a copy on the GPU, rather than
   * through a read back to the CPU. Always false when the widget is a QWidget.
   */
  bool isZeroCopy() const;

protected:
#if VTK_QTWEBGPU_USE_QRHIWIDGET
  void initialize(QRhiCommandBuffer* cb) override;
  void render(QRhiCommandBuffer* cb) override;
  void releaseResources() override;
#else
  void paintEvent(QPaintEvent* event) override;
#endif
  void resizeEvent(QResizeEvent* event) override;
  bool event(QEvent* evt) override;

  /**
   * Initialize the WebGPU render window and the interactor.
   */
  void initializeWebGPU();

  /**
   * Update the render window size based on the widget size.
   */
  void updateSize();

  vtkSmartPointer<vtkWebGPURenderWindow> RenderWindow;
  std::unique_ptr<QVTKInteractorAdapter> InteractorAdapter;

private:
  Q_DISABLE_COPY(QVTKWebGPUWidget);

  /**
   * Called at the end of every frame of the render window, on its
   * WindowFrameEvent, unless the frame is not meant to be seen, as a render for
   * a selection is not. Keeps the image and schedules a repaint that hands it
   * to Qt.
   */
  void renderWindowFrame(vtkObject* caller, unsigned long eventId, void* callData);

  /**
   * Keep the image that the render window just rendered, in whichever form the
   * widget hands it to Qt. Returns false when there is none to keep.
   */
  bool keepFrame();

  /**
   * At paint time: initialize the render window if needed, and render it when
   * the widget needs an image of a new size.
   */
  void renderForPaint();

  bool Initialized = false;
  bool InPaint = false;
  bool DoRenderInPaint = true;
  bool EnableHiDPI = true;
  int UnscaledDPI = 72;
  double CustomDevicePixelRatio = 0.0;
  unsigned long FrameObserverId = 0;
  QCursor DefaultCursor;

  struct QVTKInternals;
  std::unique_ptr<QVTKInternals> Internals;
};

VTK_ABI_NAMESPACE_END
#endif
