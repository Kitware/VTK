# Warn when a render pass has no backend implementation

`vtkCameraPass`, `vtkClearRGBPass` and `vtkToneMappingPass` moved to `RenderingCore`, and the
rendering backends implement them as `vtkOpenGLCameraPass`, `vtkOpenGLClearRGBPass` and
`vtkOpenGLToneMappingPass` for OpenGL, and `vtkWebGPUCameraPass`, `vtkWebGPUClearRGBPass` and
`vtkWebGPUToneMappingPass` for WebGPU. The classes in `RenderingCore` render nothing by themselves,
and now print a warning the first time they are asked to render instead of failing silently.

This happens with a subclass that derives from one of these classes directly and relies on the
inherited `Render()`, which used to be the OpenGL implementation. Such a subclass must derive from
the class of a backend instead. It also happens when a pass is created without a rendering backend
loaded, since `New()` then returns the class in `RenderingCore`.

The warning helps code written for VTK 9.7 move to the classes of the backends. It follows the
deprecation cycle, and will be removed with the APIs deprecated in this release.
