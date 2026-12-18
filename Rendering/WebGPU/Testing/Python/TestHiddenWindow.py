"""A window that is not shown still renders, and its frames read back.

Such a window does not present its frames (presenting would wait for the display),
so what is read back comes from the offscreen color attachment.
"""
from vtkmodules.vtkCommonCore import vtkUnsignedCharArray
from vtkmodules.vtkFiltersSources import vtkPlaneSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
)
import vtkmodules.vtkRenderingWebGPU  # noqa: F401

plane = vtkPlaneSource()
mapper = vtkPolyDataMapper()
mapper.SetInputConnection(plane.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
actor.GetProperty().SetColor(1.0, 0.0, 0.0)
actor.GetProperty().LightingOff()

renderer = vtkRenderer()
renderer.SetBackground(0.0, 0.0, 1.0)
renderer.AddActor(actor)

window = vtkRenderWindow()
window.SetSize(100, 100)
window.SetShowWindow(False)
window.AddRenderer(renderer)
renderer.ResetCamera()
renderer.GetActiveCamera().Zoom(0.5)

pixels = vtkUnsignedCharArray()
for frame in range(3):
    window.Render()
    window.GetRGBACharPixelData(0, 0, 99, 99, 0, pixels)
    corner = pixels.GetTuple(0)
    center = pixels.GetTuple(50 * 100 + 50)
    assert corner[:3] == (0.0, 0.0, 255.0), (frame, corner)
    assert center[0] > 200 and center[2] < 50, (frame, center)
