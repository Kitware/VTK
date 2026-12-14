"""Changing the active camera pose must invalidate WebGPU's cached view matrix."""

from vtkmodules.vtkCommonCore import vtkObjectFactory, vtkUnsignedCharArray
from vtkmodules.vtkFiltersSources import vtkCubeSource
from vtkmodules.vtkRenderingCore import vtkActor, vtkPolyDataMapper, vtkRenderer, vtkRenderWindow
import vtkmodules.vtkRenderingWebGPU  # register the WebGPU factory

vtkObjectFactory.SetPreferences("RenderingBackend=WebGPU")
renderer = vtkRenderer(background=(0, 0, 0))
window = vtkRenderWindow(size=(96, 96), multi_samples=0, off_screen_rendering=True)
window.AddRenderer(renderer)
window.Initialize()
assert window.initialized, "The WebGPU render window could not initialize its device."
camera = renderer.active_camera
assert camera.IsA("vtkWebGPUCamera")
cube = vtkCubeSource(center=(1, 0, 0), x_length=0.6, y_length=0.6, z_length=0.6)
actor = vtkActor(mapper=vtkPolyDataMapper(input_connection=cube.output_port))
actor.property.lighting = False
renderer.AddActor(actor)
camera.parallel_projection = True
camera.parallel_scale = 2
camera.pose = ((0, 0, 10), (0, 0, 0), (0, 1, 0))
saved = camera.pose


def lit_sides():
    window.Render()
    pixels = vtkUnsignedCharArray()
    window.GetPixelData(24, 48, 72, 48, 0, pixels, 0)
    return min(pixels.GetTuple3(0)) > 128, min(pixels.GetTuple3(48)) > 128


assert lit_sides() == (False, True)
camera.SetPose(saved[0], saved[1], (0, -1, 0))
assert lit_sides() == (True, False)
camera.pose = saved
assert lit_sides() == (False, True)
window.Finalize()
