VTK now supports render passes on WebGPU. The following render passes have WebGPU implementations:

- `vtkCameraPass`
- `vtkClearRGBPass`
- `vtkSSAAPass`

Each of these now have both OpenGL and WebGPU implementations such as `vtkOpenGLCameraPass` and `vtkWebGPUCameraPass`,
with the generic classes being moved to the `RenderingCore` module. Render passes that are not specific to OpenGL
have also been moved from `RenderingOpenGL2` to `RenderingCore`, so that they can be used with WebGPU. The moved classes are as follows:

- `vtkDefaultPass`
- `vtkLightingMapPass`
- `vtkLightsPass`
- `vtkOpaquePass`
- `vtkOverlayPass`
- `vtkRenderPassCollection`
- `vtkRenderStepsPass`
- `vtkSequencePass`
- `vtkTranslucentPass`
- `vtkVolumetricPass`

Python imports of the above classes must be changed to import from `vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`.
