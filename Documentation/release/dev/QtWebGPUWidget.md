# QVTKWebGPUWidget

`QVTKWebGPUWidget` shows a `vtkWebGPURenderWindow` inside a Qt application. It
is a `QRhiWidget`: the render window renders off screen, with no window or
WebGPU surface of its own, and the widget hands each image to Qt, which
composites it with the rest of the window, as it does
`QVTKOpenGLNativeWidget`.

The widget is never a native window. It does not turn its parent and sibling
widgets into native windows, which on macOS broke the separators of a
`QMainWindow` holding dock widgets. It works in a `QMainWindow`, `QScrollArea`
or `QMdiArea`, sibling widgets placed over it are drawn over it, and its events
go through the regular `QWidget` event path.

On macOS, when Qt draws the window with Metal and VTK runs on Dawn (built with
`VTK_USE_DAWN_WEBGPU`), each image is copied on the GPU into an IOSurface that
Qt reads directly. Elsewhere the image is read back to the CPU and uploaded to
Qt. `QVTKWebGPUWidget::isZeroCopy()` tells which path the last frame took.

The module now needs Qt 6.7 or newer, and links Qt's private Gui module for the
QRhi API, whose compatibility Qt keeps within a minor release only. A window
that also holds an OpenGL widget must use OpenGL for this widget too:
`setApi(QRhiWidget::Api::OpenGL)`.

## WebGPU texture sharing

- `vtkWebGPUConfiguration::RequestFeature()` asks for an optional device
  feature on top of the ones VTK requests itself.
- `vtkWebGPURenderWindow::GetOffscreenColorAttachmentTexture()` returns the
  texture that holds the rendered image, and
  `GetOffscreenColorAttachmentSize()` its size, which keeps the old size after
  a resize until the next render.
- `vtkWebGPUSharedTexture` imports memory that another graphics API allocated,
  so far a macOS IOSurface, and copies the render window's image into it on the
  GPU. With `OpaqueOn()`, the copy sets every alpha to 1.
- `vtkWebGPURenderWindow::Frame()` now invokes `vtkCommand::WindowFrameEvent`,
  as `vtkGenericOpenGLRenderWindow` does. The widget takes each image on that
  event, so an image drawn with `SetRGBACharPixelData()` and `Frame()`, such as
  the rubber band of an interactor style, shows up too.

## Custom surfaces

`vtkWebGPURenderWindow` can also present into a surface that the application
creates:

- `void SetCustomSurfaceDescriptor(const WGPUSurfaceDescriptor* descriptor)`
- `const WGPUSurfaceDescriptor* GetCustomSurfaceDescriptor() const`

When a custom surface descriptor is provided before `Initialize()` is called,
the render window uses it directly and bypasses the usual platform-specific
path that creates a new native window.

Because the custom descriptor is tied to the active platform and WebGPU
backend, it is not included in VTK's marshalling or serialization system. It
cannot be safely serialized, replayed, or restored across sessions, so
applications that persist render windows should not expect this state to
survive serialization.
