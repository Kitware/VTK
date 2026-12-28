# Shadow map passes in every rendering backend

`vtkShadowMapPass` and `vtkShadowMapBakerPass` moved from `RenderingOpenGL2` to `RenderingCore`,
and each rendering backend implements them: `vtkOpenGLShadowMapPass` and
`vtkOpenGLShadowMapBakerPass` hold the OpenGL implementation, unchanged, and
`vtkWebGPUShadowMapPass` and `vtkWebGPUShadowMapBakerPass` the WebGPU one.
`vtkShadowMapPass::New()` and `vtkShadowMapBakerPass::New()` return the implementation of the
backend in use, so an application that builds its render passes with them, as in
`TestShadowMapPass`, draws shadows with the WebGPU backend without any change.

**Python scripts must change their imports**: `from vtkmodules.vtkRenderingOpenGL2 import
vtkShadowMapPass`, as in the shadow examples, now raises an `ImportError`. Import
`vtkShadowMapPass` and `vtkShadowMapBakerPass` from `vtkmodules.vtkRenderingCore` instead;
`vtkmodules.all` and `import vtk` still have them. C++ includes need no change.

The WebGPU passes ask their renderer to draw its shadow maps, as `vtkRenderer::SetUseShadows()`
does, with the `Resolution` of the baker. The WebGPU renderer draws the maps itself, so it does
not use the `DelegatePass` of the baker, and it does not composite them: a `CompositeZPass` makes
the baker warn once. `ExponentialConstant` only applies to the exponential shadow maps of OpenGL.

To migrate:

- `#include "vtkShadowMapPass.h"` and `#include "vtkShadowMapBakerPass.h"` keep working, since
  `RenderingOpenGL2` depends on `RenderingCore`. Python imports must use
  `vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`, see above.
- The OpenGL specific methods moved to the OpenGL classes: `GetShadowMaps()` and
  `GetLightCameras()` to `vtkOpenGLShadowMapBakerPass`, and `ShadowMapTransforms()`,
  `GetShadowMapTextureUnits()`, `GetFragmentDeclaration()` and `GetFragmentImplementation()` to
  `vtkOpenGLShadowMapPass`. Those four remain on `vtkShadowMapPass`, deprecated: they return what
  the OpenGL pass computes, and empty values with another backend. So do the shader hooks of
  `vtkOpenGLRenderPass` and `SetActiveDrawBuffers()`/`GetActiveDrawBuffers()`, on both classes.
  Create the OpenGL classes directly, or `SafeDownCast()` the passes to them.
- The passes no longer derive from `vtkOpenGLRenderPass`: a subclass that overrides their shader
  hooks (`PreReplaceShaderValues()`, `PostReplaceShaderValues()`, `SetShaderParameters()`,
  `GetShaderStageMTime()`) derives from `vtkOpenGLShadowMapPass` or
  `vtkOpenGLShadowMapBakerPass` instead, whose hooks keep the same signatures and are called by the
  mappers as before. Both classes keep `SetActiveDrawBuffers()` and `GetActiveDrawBuffers()`.
- A subclass that derives from the `RenderingCore` classes directly draws nothing and warns once,
  as the other passes the backends implement do.

An OpenGL pass given a renderer of another backend, which crashed, now warns once and draws no
shadows; `vtkOpenGLShadowMapPass` still renders its delegate. The OpenGL baker creates its default
camera pass and its light cameras for OpenGL, so the shadows of an OpenGL renderer no longer crash
when the object factory prefers another backend after the renderer was created. The WebGPU passes do the same with a
renderer that is not a `vtkWebGPURenderer`.
