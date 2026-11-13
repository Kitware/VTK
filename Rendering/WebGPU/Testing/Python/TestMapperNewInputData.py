"""A mapper given new data with SetInputData draws the new data, also in a renderer
without cullers (which otherwise ask the mapper for its bounds every frame)."""

from vtkmodules.vtkCommonCore import vtkUnsignedCharArray
from vtkmodules.vtkFiltersSources import vtkPlaneSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
)

import vtkmodules.vtkRenderingWebGPU  # noqa: F401, for webgpu
import vtkmodules.vtkRenderingUI  # noqa: F401

SIZE = 100
BACKGROUND = (0, 0, 0)


def plane(x0, x1):
    source = vtkPlaneSource(origin=(x0, -1, 0), point1=(x1, -1, 0), point2=(x0, 1, 0))
    source.Update()
    return source.GetOutput()


def drawn(window, x):
    pixels = vtkUnsignedCharArray()
    window.GetPixelData(x, SIZE // 2, x, SIZE // 2, 0, pixels, 0)
    return pixels.GetTuple(0) != BACKGROUND


mapper = vtkPolyDataMapper()
mapper.SetInputData(plane(-1, -0.1))
actor = vtkActor(mapper=mapper)
actor.GetProperty().SetColor(1, 1, 1)
actor.GetProperty().LightingOff()

renderer = vtkRenderer()
renderer.GetCullers().RemoveAllItems()
renderer.AddActor(actor)
renderer.SetBackground(*BACKGROUND)
camera = renderer.GetActiveCamera()
camera.ParallelProjectionOn()
camera.SetParallelScale(1)
camera.SetPosition(0, 0, 5)
camera.SetFocalPoint(0, 0, 0)

window = vtkRenderWindow()
window.SetSize(SIZE, SIZE)
window.AddRenderer(renderer)
window.Render()
assert drawn(window, SIZE // 4), "the first input is not drawn"
assert not drawn(window, 3 * SIZE // 4)

# The new input replaces the old, which nothing else holds once the mapper lets go.
mapper.SetInputData(plane(0.1, 1))
window.Render()
assert drawn(window, 3 * SIZE // 4), "the new input is not drawn"
assert not drawn(window, SIZE // 4), "the old input is still drawn"
