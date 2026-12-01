#!/usr/bin/env python
from vtkmodules.vtkFiltersGeneral import vtkAxisAlignedReflectionFilter
from vtkmodules.vtkFiltersSources import vtkConeSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkCompositePolyDataMapper,
    vtkRenderWindow,
    vtkRenderWindowInteractor,
    vtkRenderer,
)
import vtkmodules.vtkInteractionStyle
import vtkmodules.vtkRenderingFreeType
import vtkmodules.vtkRenderingOpenGL2
from vtkmodules.util.misc import vtkGetDataRoot
VTK_DATA_ROOT = vtkGetDataRoot()

cone = vtkConeSource()
reflect = vtkAxisAlignedReflectionFilter()
reflect.SetInputConnection(cone.GetOutputPort())
reflect.SetPlaneModeToXMax()
reflect2 = vtkAxisAlignedReflectionFilter()
reflect2.SetInputConnection(reflect.GetOutputPort())
reflect2.SetPlaneModeToYMax()
reflect3 = vtkAxisAlignedReflectionFilter()
reflect3.SetInputConnection(reflect2.GetOutputPort())
reflect3.SetPlaneModeToZMax()
mapper = vtkCompositePolyDataMapper()
mapper.SetInputConnection(reflect3.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
ren1 = vtkRenderer()
ren1.AddActor(actor)
renWin = vtkRenderWindow()
renWin.AddRenderer(ren1)
renWin.SetSize(200,200)
iren = vtkRenderWindowInteractor()
iren.SetRenderWindow(renWin)
iren.Initialize()
renWin.Render()
# --- end of script --
