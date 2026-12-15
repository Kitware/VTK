"""Batched labels with no background or frame draw only their glyphs.

Each label is drawn as three quads (glyphs, background, frame). Drawn as a
triangle strip instead of a list, the strip's joining triangles smeared copies
of the glyphs beside every label.
"""
from vtkmodules.vtkCommonCore import vtkPoints, vtkStringArray
from vtkmodules.vtkCommonDataModel import vtkPolyData
from vtkmodules.vtkRenderingCore import (
    vtkActor2D,
    vtkRenderer,
    vtkRenderWindow,
    vtkRenderWindowInteractor,
)
from vtkmodules.vtkRenderingLabel import vtkBatchedLabeledDataMapper
import vtkmodules.vtkInteractionStyle  # noqa: F401
import vtkmodules.vtkRenderingFreeType  # noqa: F401
import vtkmodules.vtkRenderingUI  # noqa: F401
import vtkmodules.vtkRenderingWebGPU  # noqa: F401

points = vtkPoints()
labels = vtkStringArray()
labels.SetName("labels")
for row, texts in enumerate([["-20", "-10", "0", "10", "20"], ["5", "15", "25"]]):
    for column, text in enumerate(texts):
        points.InsertNextPoint(-0.8 + 0.4 * column, 0.4 - 0.8 * row, 0.0)
        labels.InsertNextValue(text)
polydata = vtkPolyData()
polydata.SetPoints(points)
polydata.GetPointData().AddArray(labels)

mapper = vtkBatchedLabeledDataMapper()
mapper.SetLabelModeToLabelFieldData()
mapper.SetFieldDataName("labels")
mapper.SetInputData(polydata)
mapper.GetLabelTextProperty().SetFontSize(24)
actor = vtkActor2D()
actor.SetMapper(mapper)

renderer = vtkRenderer()
renderer.SetBackground(0.1, 0.1, 0.2)
renderer.AddActor(actor)
renderer.GetActiveCamera().ParallelProjectionOn()
renderer.GetActiveCamera().SetParallelScale(1.0)

renWin = vtkRenderWindow()
renWin.SetSize(400, 300)
renWin.AddRenderer(renderer)
iren = vtkRenderWindowInteractor()
iren.SetRenderWindow(renWin)
renWin.Render()
