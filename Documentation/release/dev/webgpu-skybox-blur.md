# vtkHexagonalBokehBlurPass for WebGPU

`vtkHexagonalBokehBlurPass` moved from `RenderingOpenGL2` to `RenderingCore`, and the WebGPU
backend now implements it as `vtkWebGPUHexagonalBokehBlurPass`, with the same blur as the OpenGL
implementation, now `vtkOpenGLHexagonalBokehBlurPass`. `vtkHexagonalBokehBlurPass::New()` returns
the implementation of the active backend through the object factory. With WebGPU, the pass blurs
everything its renderer draws, rather than only what its delegate draws, and it can be combined
with `vtkToneMappingPass` in the same renderer.

Python imports of `vtkHexagonalBokehBlurPass` must be changed to import from
`vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`. The class still derives
from `vtkImageProcessingPass`, which moved to `RenderingCore` as well, and keeps its
`CircleOfConfusionRadius`.
