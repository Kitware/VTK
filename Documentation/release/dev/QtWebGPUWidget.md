# QVTKWebGPUWidget

`QVTKWebGPUWidget` is no longer a native window. Its `vtkWebGPURenderWindow`
renders off screen and the widget hands each image to Qt, which composites it
with the rest of the window, as it does `QVTKOpenGLNativeWidget`. The widget no
longer turns its parent and sibling widgets into native windows, which on macOS
broke the separators of a `QMainWindow` holding dock widgets, and the module no
longer requires Qt 6 on X11.

With Qt 6.7 or newer the widget is a `QRhiWidget`, which needs Qt's private Gui
module. When VTK is built with `VTK_USE_DAWN_WEBGPU` and runs on Dawn, each
image reaches Qt on the GPU with Metal on macOS, Direct3D 11 on Windows and
OpenGL on Linux; otherwise it is read back to the CPU.
`QVTKWebGPUWidget::isZeroCopy()` tells which path the last frame took.

With an older Qt, or with the new `VTK_QTWEBGPU_USE_QRHIWIDGET` option off, the
widget is a `QWidget` that reads every image back to the CPU.
`vtkGUISupportQtWebGPUConfigure.h` defines `VTK_QTWEBGPU_USE_QRHIWIDGET` to 1
or 0 accordingly. The `QVTKWebGPUWidget` class documentation has the details.

On macOS and Windows, Qt draws a window that holds a `QRhiWidget` with Metal or
Direct3D 11 by default, so a window that also holds an OpenGL widget, such as
`QVTKOpenGLNativeWidget`, needs `setApi(QRhiWidget::Api::OpenGL)` on the
`QVTKWebGPUWidget`. With the native surface gone, `QVTKWebGPUWidget.h` no longer
declares the protected `createSurfaceDescriptor()` nor includes `vtk_wgpu.h`;
include `vtk_wgpu.h` directly to use the WebGPU C API.

## WebGPU texture sharing

- `vtkWebGPUConfiguration::RequestFeature()` asks for an optional device
  feature on top of the ones VTK requests itself.
- `vtkWebGPURenderWindow::GetOffscreenColorAttachmentTexture()` returns the
  texture that holds the rendered image, and
  `GetOffscreenColorAttachmentSize()` its size, which keeps the old size after
  a resize until the next render.
- `vtkWebGPUSharedTexture` imports memory that another graphics API allocated,
  and copies the render window's image into it on the GPU: a macOS IOSurface
  (`ImportIOSurface()`), a DXGI shared handle (`ImportDXGISharedHandle()`), or
  Vulkan memory exported as a file descriptor (`ImportOpaqueFD()`), which comes
  with a semaphore to wait on (`TakeVkSemaphoreFD()`). With `OpaqueOn()`, the
  copy sets every alpha to 1.
- Configuring with `VTK_USE_DAWN_WEBGPU` compares VTK's declarations of Dawn's
  extensions with those of the Dawn found, and fails if they differ, as they do
  across Dawn releases.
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
