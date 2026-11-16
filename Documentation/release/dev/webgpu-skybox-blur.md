# vtkHexagonalBokehBlurPass moved to RenderingCore

`vtkHexagonalBokehBlurPass` moved from `RenderingOpenGL2` to `RenderingCore`, so that rendering
backends other than OpenGL can implement it. The OpenGL implementation is
`vtkOpenGLHexagonalBokehBlurPass`, which `vtkHexagonalBokehBlurPass::New()` returns through the
object factory. Python imports of `vtkHexagonalBokehBlurPass` must be changed to import from
`vtkmodules.vtkRenderingCore` instead of `vtkmodules.vtkRenderingOpenGL2`. The class still derives
from `vtkImageProcessingPass`, which moved to `RenderingCore` as well, and keeps its
`CircleOfConfusionRadius`.
