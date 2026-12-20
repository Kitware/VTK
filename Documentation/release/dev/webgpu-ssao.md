# vtkSSAOPass for WebGPU

`vtkSSAOPass` moved from `RenderingOpenGL2` to `RenderingCore`, and the WebGPU backend now
implements it as `vtkWebGPUSSAOPass`, with the kernel, radius, bias, intensity and blur settings of
the OpenGL implementation, now `vtkOpenGLSSAOPass`. `vtkSSAOPass::New()` returns the implementation
of the active backend through the object factory, and `vtkRenderer::UseSSAO` now works with WebGPU
too. The WebGPU pass computes the occlusion from the depth buffer alone, with normals reconstructed
from depth, written in Slang with a WGSL fallback. It occludes everything its renderer draws rather
than only its delegate, and it does not occlude volumes, so it ignores `DepthFormat` and
`VolumeOpacityThreshold`. As with OpenGL, `vtkRenderer::UseSSAO` occludes the opaque geometry only,
and translucent geometry, volumes and overlays are drawn over it; with
`vtkWebGPURenderer::UseDeepFramebufferTransparency` off, translucent geometry is occluded too. A
WebGPU renderer that preserves the depth buffer of the renderer before it, with
`PreserveDepthBufferOn()`, also occludes its own background by that depth.

Python imports of `vtkSSAOPass` must be changed to import from `vtkmodules.vtkRenderingCore` instead
of `vtkmodules.vtkRenderingOpenGL2`. The class now derives from `vtkImageProcessingPass` rather than
`vtkOpenGLImageProcessingPass`, and keeps all its settings. Its OpenGL shader hooks,
`GetShaderStageMTime()`, `SetActiveDrawBuffers()`, textures and framebuffer are on
`vtkOpenGLSSAOPass`, which subclasses should derive from; code that calls those methods through a
`vtkSSAOPass` pointer must use a `vtkOpenGLSSAOPass` instead. Code that passes
`vtkTextureObject::Fixed32` or `vtkTextureObject::Float32` to `SetDepthFormat()` must now include
`vtkTextureObject.h` itself.
