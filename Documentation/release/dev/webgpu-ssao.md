# vtkSSAOPass moved to RenderingCore

`vtkSSAOPass` moved from `RenderingOpenGL2` to `RenderingCore`, so that rendering backends other
than OpenGL can implement it. The OpenGL implementation is `vtkOpenGLSSAOPass`, which
`vtkSSAOPass::New()` returns through the object factory. Python imports of `vtkSSAOPass` must be
changed to import from `vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`.
The class now derives from `vtkImageProcessingPass` rather than `vtkOpenGLImageProcessingPass`, and
keeps all its settings. Its OpenGL shader hooks, textures and framebuffer are on
`vtkOpenGLSSAOPass`, which subclasses should derive from. Code that passes
`vtkTextureObject::Fixed32` or `vtkTextureObject::Float32` to `SetDepthFormat()` must now include
`vtkTextureObject.h` itself.
