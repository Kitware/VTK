"""A translucent sphere lit from the side. Its back faces must be lit with their normals
reversed, as vtkOpenGLPolyDataMapper does. Forcing normals towards the camera instead
lit back faces near the silhouette from the wrong side, which showed as a ring."""

from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkLight,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
    vtkRenderWindowInteractor,
)

import vtkmodules.vtkRenderingWebGPU  # noqa: F401, for webgpu
import vtkmodules.vtkRenderingUI  # noqa: F401
import vtkmodules.vtkInteractionStyle  # noqa: F401

sphere = vtkSphereSource(theta_resolution=64, phi_resolution=64)
mapper = vtkPolyDataMapper()
sphere >> mapper
actor = vtkActor(mapper=mapper)
actor.GetProperty().SetColor(0.9, 0.9, 0.9)
actor.GetProperty().SetOpacity(0.5)
actor.GetProperty().SetSpecular(0.3)

renderer = vtkRenderer()
renderer.AddActor(actor)
renderer.SetBackground(0.2, 0.3, 0.4)
renderer.RemoveAllLights()
light = vtkLight()
light.SetLightTypeToCameraLight()
light.SetPosition(1, 0, 0.2)
light.SetFocalPoint(0, 0, 0)
renderer.AddLight(light)
camera = renderer.GetActiveCamera()
camera.SetPosition(0.4, 0.2, 0.9)
camera.SetFocalPoint(0, 0, 0)
camera.SetViewAngle(70)
renderer.ResetCameraClippingRange()

renWin = vtkRenderWindow()
renWin.SetSize(300, 300)
renWin.AddRenderer(renderer)
iren = vtkRenderWindowInteractor()
iren.SetRenderWindow(renWin)
renWin.Render()
