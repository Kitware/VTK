"""A hardware selection from a window that has never rendered renders it first."""
from vtkmodules.vtkCommonDataModel import vtkDataObject
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkHardwareSelector,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
)
import vtkmodules.vtkRenderingOpenGL2  # noqa: F401

sphere = vtkSphereSource()
mapper = vtkPolyDataMapper()
mapper.SetInputConnection(sphere.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
renderer = vtkRenderer()
renderer.AddActor(actor)
window = vtkRenderWindow()
window.SetSize(300, 300)
window.SetOffScreenRendering(True)
window.AddRenderer(renderer)

selector = vtkHardwareSelector()
selector.SetRenderer(renderer)
selector.SetFieldAssociation(vtkDataObject.FIELD_ASSOCIATION_CELLS)
selector.SetArea(0, 0, 299, 299)
selection = selector.Select()

assert not window.GetNeverRendered()
assert selection.GetNumberOfNodes() == 1
assert selection.GetNode(0).GetSelectionList().GetNumberOfTuples() > 0
