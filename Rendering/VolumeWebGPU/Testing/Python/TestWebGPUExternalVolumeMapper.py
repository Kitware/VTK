# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""A volume whose picture Python renders (vtkWebGPUExternalVolumeMapper), blended over
the opaque geometry.

- The mapper reads the depth the opaque geometry left, calls RenderImage once a render,
  and blends the picture (smaller than the viewport, stretched) over it; with NeedsDepth
  off it reads no depth.
- A volume is blended before the renderers drawn after its own: a sphere on a higher
  layer stays in front of it.
- A capture at a tile scale has it.
- Renderers sharing the mapper, side by side or in another window, each get their own
  picture.
- With an occlusion culler, which records the frame twice, it is asked once.
- Its bounds, given or from a composite input, are the same through every accessor.
- A subclass still renders once only the volume holds it; a plain mapper renders with a
  RenderEvent observer.
"""

import gc

from vtkmodules.vtkCommonCore import vtkCommand, vtkFloatArray, vtkUnsignedCharArray
from vtkmodules.vtkCommonDataModel import vtkImageData, vtkMultiBlockDataSet
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkRenderingCore import (
    vtkActor,
    vtkPolyDataMapper,
    vtkRenderer,
    vtkRenderWindow,
    vtkVolume,
    vtkWindowToImageFilter,
)
from vtkmodules.vtkRenderingVolumeWebGPU import vtkWebGPUExternalVolumeMapper
import vtkmodules.vtkRenderingUI  # noqa: F401
import vtkmodules.vtkInteractionStyle  # noqa: F401
from vtkmodules.vtkRenderingWebGPU import vtkWebGPUComputeOcclusionCuller
from vtkmodules.util.vtkWebGPUVolumeMapper import VTKPythonWebGPUVolumeMapperBase

SIZE = 64
GREEN = (0.0, 0.5, 0.0, 0.5)  # premultiplied: half-transparent green
RED = (1.0, 0.0, 0.0, 1.0)


class Fog(VTKPythonWebGPUVolumeMapperBase):
    """One color over the viewport (per renderer, if given a dict), at half its size;
    records the renderer and the depth it was given."""

    def __init__(self, color=GREEN):
        VTKPythonWebGPUVolumeMapperBase.__init__(self)
        self.color = color
        self.calls = []
        self.images = []

    def RenderImage(self, renderer, volume):
        w, h = self.GetDepthSize()
        depth = self.GetDepth()
        span = depth.GetRange() if w > 0 and depth.GetNumberOfTuples() == w * h else None
        self.calls.append((renderer, (w, h), span))
        color = self.color[renderer] if isinstance(self.color, dict) else self.color
        width, height = renderer.GetSize()
        width, height = max(1, width // 2), max(1, height // 2)
        image = vtkFloatArray(number_of_components=4)
        image.SetNumberOfTuples(width * height)
        for component, value in enumerate(color):
            image.FillComponent(component, value)
        self.images.append(image)  # read before RenderImage returns; kept anyway
        self.SetImage(image, width, height)


def placeholder():
    """A volume needs an input; the mapper draws whatever Python makes of it."""
    return vtkImageData(dimensions=(2, 2, 2))


def solid_sphere(color, radius=0.5):
    sphere = vtkSphereSource(radius=radius, theta_resolution=32, phi_resolution=32)
    actor = vtkActor(mapper=vtkPolyDataMapper())
    actor.mapper.SetInputConnection(sphere.GetOutputPort())
    actor.property.SetColor(*color)
    actor.property.SetAmbient(1.0)
    actor.property.SetDiffuse(0.0)
    return actor


def fog_volume(fog):
    fog.SetInputDataObject(placeholder())
    fog.SetBounds(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0)
    return vtkVolume(mapper=fog)


def offscreen_window(size=(SIZE, SIZE)):
    window = vtkRenderWindow(size=size)
    window.SetOffScreenRendering(True)
    return window


def pixel(window, x, y):
    rgba = vtkUnsignedCharArray()
    window.GetRGBACharPixelData(x, y, x, y, 0, rgba)
    return rgba.GetTuple(0)[:3]


def near(value, expected, tolerance=8):
    return all(abs(v - e) <= tolerance for v, e in zip(value, expected))


def test_blended_over_the_geometry():
    fog = Fog()
    renderer = vtkRenderer(background=(0.0, 0.0, 0.0))
    renderer.AddActor(solid_sphere((1.0, 0.0, 0.0)))
    renderer.AddVolume(fog_volume(fog))
    window = offscreen_window()
    window.AddRenderer(renderer)
    renderer.ResetCamera()
    window.Render()

    # Asked once, with the viewport's depth: the sphere nearer than the far plane.
    assert len(fog.calls) == 1, fog.calls
    _, size, span = fog.calls[0]
    assert size == (SIZE, SIZE), size
    assert span is not None and span[0] < 1.0 and span[1] == 1.0, span
    # The picture, stretched over the viewport, over the background and the sphere.
    assert near(pixel(window, 2, 2), (0, 128, 0)), pixel(window, 2, 2)
    assert near(pixel(window, SIZE // 2, SIZE // 2), (128, 128, 0)), pixel(
        window, SIZE // 2, SIZE // 2
    )

    # Without the depth, it is not read.
    fog.NeedsDepthOff()
    window.Render()
    assert len(fog.calls) == 2 and fog.calls[1][1:] == ((0, 0), None), fog.calls

    # A capture at a tile scale has the volume too.
    capture = vtkWindowToImageFilter(input=window, scale=2)
    capture.Update()
    image = capture.GetOutput()
    assert image.GetDimensions()[:2] == (2 * SIZE, 2 * SIZE), image.GetDimensions()
    corner = image.GetPointData().GetScalars().GetTuple(2 * 2 * SIZE + 2)[:3]
    assert near(corner, (0, 128, 0)), corner


def test_later_layers_stay_in_front():
    fog = Fog(RED)
    below = vtkRenderer(background=(0.0, 0.0, 0.0))
    below.AddVolume(fog_volume(fog))
    above = vtkRenderer()
    above.SetLayer(1)
    above.AddActor(solid_sphere((0.0, 0.0, 1.0)))
    window = offscreen_window()
    window.SetNumberOfLayers(2)
    window.AddRenderer(below)
    window.AddRenderer(above)
    above.SetActiveCamera(below.GetActiveCamera())
    below.ResetCamera()
    window.Render()
    assert near(pixel(window, 2, 2), (255, 0, 0)), pixel(window, 2, 2)
    centre = pixel(window, SIZE // 2, SIZE // 2)
    assert near(centre, (0, 0, 255)), f"the volume covers the layer above it: {centre}"


def test_renderers_sharing_the_mapper():
    left = vtkRenderer(background=(0.0, 0.0, 0.0), viewport=(0.0, 0.0, 0.5, 1.0))
    right = vtkRenderer(background=(0.0, 0.0, 0.0), viewport=(0.5, 0.0, 1.0, 1.0))
    fog = Fog({left: (1.0, 0.0, 0.0, 1.0), right: (0.0, 1.0, 0.0, 1.0)})
    fog.SetInputDataObject(placeholder())
    fog.SetBounds(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0)
    for renderer in (left, right):
        renderer.AddVolume(vtkVolume(mapper=fog))
        renderer.ResetCamera()
    window = offscreen_window((2 * SIZE, SIZE))
    window.AddRenderer(left)
    window.AddRenderer(right)
    window.Render()
    assert near(pixel(window, SIZE // 2, SIZE // 2), (255, 0, 0)), pixel(window, SIZE // 2, SIZE // 2)
    assert near(pixel(window, SIZE + SIZE // 2, SIZE // 2), (0, 255, 0)), pixel(
        window, SIZE + SIZE // 2, SIZE // 2
    )

    # The same mapper in another window, with a device of its own.
    other = vtkRenderer(background=(0.0, 0.0, 0.0))
    fog.color[other] = (0.0, 0.0, 1.0, 1.0)
    other.AddVolume(vtkVolume(mapper=fog))
    other.ResetCamera()
    second = offscreen_window()
    second.AddRenderer(other)
    second.Render()
    assert near(pixel(second, SIZE // 2, SIZE // 2), (0, 0, 255)), pixel(second, SIZE // 2, SIZE // 2)


def test_once_with_an_occlusion_culler():
    window = offscreen_window()
    window.Initialize()  # the culler uses the window's device
    renderer = vtkRenderer(background=(0.0, 0.0, 0.0))
    renderer.GetCullers().RemoveAllItems()
    culler = vtkWebGPUComputeOcclusionCuller()
    culler.SetRenderWindow(window)
    renderer.GetCullers().AddItem(culler)
    renderer.UseRenderBundlesOff()
    fog = Fog()
    renderer.AddVolume(fog_volume(fog))
    window.AddRenderer(renderer)
    renderer.ResetCamera()
    window.Render()
    assert len(fog.calls) == 1, f"asked {len(fog.calls)} times in one render"
    assert near(pixel(window, 2, 2), (0, 128, 0)), pixel(window, 2, 2)


def test_bounds():
    fog = Fog()
    fog.SetBounds(2.0, 4.0, 6.0, 8.0, 10.0, 12.0)
    given = (2.0, 4.0, 6.0, 8.0, 10.0, 12.0)
    assert fog.GetBounds() == given, fog.GetBounds()
    out = [0.0] * 6
    fog.GetBounds(out)
    assert tuple(out) == given, out
    assert fog.GetCenter() == (3.0, 7.0, 11.0), fog.GetCenter()

    # A composite input's own bounds, without SetBounds.
    blocks = vtkMultiBlockDataSet()
    blocks.SetNumberOfBlocks(1)
    blocks.SetBlock(0, vtkImageData(dimensions=(3, 4, 5)))
    composite = Fog()
    composite.SetInputDataObject(blocks)
    assert composite.GetBounds() == (0.0, 2.0, 0.0, 3.0, 0.0, 4.0), composite.GetBounds()


def test_held_by_the_volume_only():
    calls = []

    class Counted(Fog):
        def RenderImage(self, renderer, volume):
            calls.append(volume)
            Fog.RenderImage(self, renderer, volume)

    renderer = vtkRenderer(background=(0.0, 0.0, 0.0))
    volume = fog_volume(Counted())
    gc.collect()
    renderer.AddVolume(volume)
    window = offscreen_window()
    window.AddRenderer(renderer)
    renderer.ResetCamera()
    window.Render()
    assert calls == [volume], calls
    assert near(pixel(window, 2, 2), (0, 128, 0)), pixel(window, 2, 2)


def test_an_observer():
    mapper = vtkWebGPUExternalVolumeMapper()
    seen = []

    def render_image(caller, event):
        seen.append((caller.GetCurrentRenderer(), caller.GetCurrentVolume()))
        width, height = caller.GetDepthSize()
        image = vtkFloatArray(number_of_components=4)
        image.SetNumberOfTuples(width * height)
        for component, value in enumerate((0.0, 0.0, 1.0, 1.0)):
            image.FillComponent(component, value)
        caller.SetImage(image, width, height)

    mapper.AddObserver(vtkCommand.RenderEvent, render_image)
    renderer = vtkRenderer(background=(0.0, 0.0, 0.0))
    volume = fog_volume(mapper)
    renderer.AddVolume(volume)
    window = offscreen_window()
    window.AddRenderer(renderer)
    renderer.ResetCamera()
    window.Render()
    assert seen == [(renderer, volume)], seen
    assert mapper.GetCurrentRenderer() is None and mapper.GetCurrentVolume() is None
    assert near(pixel(window, 2, 2), (0, 0, 255)), pixel(window, 2, 2)


test_blended_over_the_geometry()
test_later_layers_stay_in_front()
test_renderers_sharing_the_mapper()
test_once_with_an_occlusion_culler()
test_bounds()
test_held_by_the_volume_only()
test_an_observer()
