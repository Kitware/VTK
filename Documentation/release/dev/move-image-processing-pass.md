# vtkImageProcessingPass moved to RenderingCore

`vtkImageProcessingPass` moved from `RenderingOpenGL2` to `RenderingCore`, so that the
post-processing passes of every rendering backend can derive from it. It keeps its `DelegatePass`,
and applications that hold their post-processing pass as a `vtkImageProcessingPass`, such as
ParaView, need no change.

Its OpenGL parts moved to the new `vtkOpenGLImageProcessingPass`, from which the OpenGL
post-processing passes now derive: `RenderDelegate()`, `InitializeRenderTarget()`, and the shader
hooks and `PreRender()` of `vtkOpenGLRenderPass`. Neither class is a `vtkOpenGLRenderPass` anymore:
`vtkOpenGLImageProcessingPass` registers a helper render pass with the props, which forwards the
shader hooks to it. A class that derives from `vtkImageProcessingPass` and uses any of these
methods must derive from `vtkOpenGLImageProcessingPass` instead.

Python imports of `vtkImageProcessingPass` must be changed to import from
`vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`.
