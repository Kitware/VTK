"""A render window whose WebGPU implementation cannot be loaded reports it and does not crash."""
import os

# Must be set before the first WebGPU call loads the implementation.
os.environ["VTK_WEBGPU_LIBRARY"] = os.path.join(os.path.dirname(__file__), "no-such-webgpu-library")

from vtkmodules.vtkCommonCore import vtkCommand, vtkUnsignedCharArray
from vtkmodules.vtkCommonDataModel import vtkDataObject
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkHardwareSelector,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
)
import vtkmodules.vtkRenderingWebGPU  # noqa: F401

errors = []


def record(caller, event, calldata=None):
    errors.append(caller.GetClassName())


record.CallDataType = "string0"

sphere = vtkSphereSource()
mapper = vtkPolyDataMapper()
mapper.SetInputConnection(sphere.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
renderer = vtkRenderer()
renderer.AddActor(actor)
window = vtkRenderWindow()
window.SetSize(64, 64)
window.SetOffScreenRendering(True)
window.AddRenderer(renderer)
window.AddObserver(vtkCommand.ErrorEvent, record)
window.GetWGPUConfiguration().AddObserver(vtkCommand.ErrorEvent, record)

window.Render()
window.Render()
assert "vtkWebGPURenderWindow" in errors, errors
assert not window.GetInitialized()

pixels = vtkUnsignedCharArray()
window.GetRGBACharPixelData(0, 0, 63, 63, 0, pixels)
assert pixels.GetNumberOfTuples() == 64 * 64

selector = vtkHardwareSelector()
selector.SetRenderer(renderer)
selector.SetFieldAssociation(vtkDataObject.FIELD_ASSOCIATION_CELLS)
selector.SetArea(0, 0, 63, 63)
selection = selector.Select()
assert selection is None or selection.GetNumberOfNodes() == 0
