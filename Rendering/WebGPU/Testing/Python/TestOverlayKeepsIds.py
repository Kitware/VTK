"""A renderer on a layer above another keeps what is below it, the ids target included:
its background must not write the ids, which do not blend, over the scene's (they are
what hardware selection reads, and what a surface LIC convolves)."""

from vtkmodules.vtkCommonCore import vtkTypeUInt32Array
from vtkmodules.vtkFiltersSources import vtkPlaneSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
)

import vtkmodules.vtkRenderingWebGPU  # noqa: F401  for WebGPU

SIZE = 100

plane = vtkPlaneSource(origin=(-0.5, -0.5, 0), point1=(0.5, -0.5, 0), point2=(-0.5, 0.5, 0))
mapper = vtkPolyDataMapper()
mapper.SetInputConnection(plane.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
scene = vtkRenderer()
scene.AddActor(actor)
window = vtkRenderWindow()
window.SetOffScreenRendering(True)
window.SetSize(SIZE, SIZE)
window.AddRenderer(scene)
scene.ResetCamera()


def ids_at_centre():
    ids = vtkTypeUInt32Array()
    window.GetIdsData(SIZE // 2, SIZE // 2, SIZE // 2, SIZE // 2, ids)
    return ids.GetTuple(0)


def ids_at_corner():
    ids = vtkTypeUInt32Array()
    window.GetIdsData(1, 1, 1, 1, ids)
    return ids.GetTuple(0)


window.Render()
alone = ids_at_centre()
background = ids_at_corner()
assert alone != background, (alone, background)

window.SetNumberOfLayers(2)
overlay = vtkRenderer()
overlay.SetLayer(1)
overlay.InteractiveOff()
window.AddRenderer(overlay)
window.Render()
assert ids_at_centre() == alone, (ids_at_centre(), alone)
