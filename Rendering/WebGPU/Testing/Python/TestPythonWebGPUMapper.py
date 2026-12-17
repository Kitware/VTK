"""A Python mapper (vtkmodules.util.vtkMapper.VTKPythonMapperBase) that sets up its own
Slang customization from its input in RequestSlang: its shader property is used instead
of the actor's, RequestSlang runs again when the input changes, a mapper that drops its
property draws as a plain mapper, and a serializer writes it as the
vtkWebGPUPolyDataMapper it is."""

import json
import sys

from vtkmodules.test import Testing
from vtkmodules.util.vtkMapper import VTKPythonMapperBase
from vtkmodules.vtkCommonCore import vtkFloatArray, vtkTypeUInt32Array, vtkUnsignedCharArray
from vtkmodules.vtkFiltersCore import vtkTriangleFilter
from vtkmodules.vtkFiltersSources import vtkPlaneSource
from vtkmodules.vtkRenderingCore import vtkActor, vtkRenderer, vtkRenderWindow
from vtkmodules.vtkRenderingSlang import vtkSlangShaderManager
from vtkmodules.vtkRenderingWebGPU import vtkWebGPURenderWindow, vtkWebGPUShaderProperty

SIZE = 100

# Each cell's colour is a row of `palette`, chosen by the cell array "which".
MODULE = """
module mapper_colors;
import slangkit_hooks;
public struct MapperColors : IShaderHooks {
  StructuredBuffer<float> palette;
  StructuredBuffer<uint> which;
  public override void color(inout FragmentContext f) {
    uint row = which[f.cellId];
    f.diffuseColor = float3(palette[3 * row], palette[3 * row + 1], palette[3 * row + 2]);
  }
  public override void lit(inout FragmentContext f) {
    f.color = float4(f.diffuseColor, 1.f);
  }
};
"""

# The actor's own customization: blue everywhere, which the mapper's replaces.
ACTOR_MODULE = """
module actor_blue;
import slangkit_hooks;
public struct ActorBlue : IShaderHooks {
  public override void lit(inout FragmentContext f) { f.color = float4(0.f, 0.f, 1.f, 1.f); }
};
"""


class CellBufferMapper(VTKPythonMapperBase):
    """Colours each cell from the input's cell array "which" through a palette."""

    def __init__(self, **kwargs):
        super().__init__(**kwargs)
        self.slang = vtkWebGPUShaderProperty()
        self.slang.SetSlangModule(MODULE)
        self.slang.SetSlangSpecialization("IShaderHooks", "MapperColors")
        self.palette = vtkFloatArray()
        for value in (1, 0, 0, 0, 1, 0, 0, 0, 1):
            self.palette.InsertNextValue(value)
        self.slang.SetSlangBuffer("hooks.palette", self.palette)
        self.requests = 0
        self.plain = False

    def RequestSlang(self, renderer, actor):
        assert renderer is not None and actor is not None, (renderer, actor)
        self.requests += 1
        which = self.GetInput().GetCellData().GetArray("which")
        if self.plain or which is None:
            self.SetSlangShaderProperty(None)
            return
        self.slang.SetSlangBuffer("hooks.which", which)
        self.SetSlangShaderProperty(self.slang)


def plane_with(rows):
    plane = vtkPlaneSource()
    plane.SetResolution(2, 1)
    plane.Update()
    data = plane.GetOutput()
    which = vtkTypeUInt32Array()
    which.SetName("which")
    for row in rows:
        which.InsertNextValue(row)
    data.GetCellData().AddArray(which)
    return data


def triangulated_plane(row):
    plane = vtkPlaneSource()
    plane.SetResolution(4, 4)
    tri = vtkTriangleFilter()
    tri.SetInputConnection(plane.GetOutputPort())
    tri.Update()
    data = tri.GetOutput()
    which = vtkTypeUInt32Array()
    which.SetName("which")
    for _ in range(data.GetNumberOfCells()):
        which.InsertNextValue(row)
    data.GetCellData().AddArray(which)
    return data


def pixel(window, x, y):
    pixels = vtkUnsignedCharArray()
    window.GetPixelData(x, y, x, y, 1, pixels, 0)
    return tuple(int(pixels.GetValue(i)) for i in range(3))


def near(p, q):
    return all(abs(a - b) <= 1 for a, b in zip(p, q))


def count_near(window, color):
    pixels = vtkUnsignedCharArray()
    window.GetPixelData(0, 0, SIZE - 1, SIZE - 1, 1, pixels, 0)
    total = pixels.GetNumberOfTuples()
    matched = sum(
        1
        for i in range(total)
        if near(tuple(int(pixels.GetComponent(i, c)) for c in range(3)), color)
    )
    return matched, total


window = vtkRenderWindow()
if not isinstance(window, vtkWebGPURenderWindow):
    sys.exit("this test needs the WebGPU rendering backend")
if not vtkSlangShaderManager.IsSlangAvailable():
    print("Slang is unavailable; skipping.")
    Testing.skip()
window.SetSize(SIZE, SIZE)
window.SetShowWindow(False)
window.SetUseOffScreenBuffers(True)

mapper = CellBufferMapper()
mapper.SetInputData(plane_with([0, 1]))
actor = vtkActor()
actor.SetMapper(mapper)
actor.GetProperty().SetColor(1, 1, 0)
actor.GetProperty().SetAmbient(1)
actor.GetProperty().SetDiffuse(0)
actor_property = actor.GetShaderProperty()
actor_property.SetSlangModule(ACTOR_MODULE)
actor_property.SetSlangSpecialization("IShaderHooks", "ActorBlue")
renderer = vtkRenderer()
renderer.SetBackground(0, 0, 0)
renderer.AddActor(actor)
window.AddRenderer(renderer)
renderer.ResetCamera()
renderer.GetActiveCamera().Zoom(1.5)

LEFT, RIGHT, MIDDLE = SIZE // 4, 3 * SIZE // 4, SIZE // 2

window.Render()
assert mapper.requests >= 1, "RequestSlang was not called"
assert near(pixel(window, LEFT, MIDDLE), (255, 0, 0)), pixel(window, LEFT, MIDDLE)
assert near(pixel(window, RIGHT, MIDDLE), (0, 255, 0)), pixel(window, RIGHT, MIDDLE)

# New input data: RequestSlang reads it on the next frame.
mapper.SetInputData(plane_with([2, 0]))
before = mapper.requests
window.Render()
assert mapper.requests > before, "RequestSlang was not called for the new input"
assert near(pixel(window, LEFT, MIDDLE), (0, 0, 255)), pixel(window, LEFT, MIDDLE)
assert near(pixel(window, RIGHT, MIDDLE), (255, 0, 0)), pixel(window, RIGHT, MIDDLE)

# Without its own property the mapper draws as the actor says (its blue customization).
mapper.plain = True
mapper.Modified()
window.Render()
assert mapper.GetSlangShaderProperty() is None
assert near(pixel(window, LEFT, MIDDLE), (0, 0, 255)), pixel(window, LEFT, MIDDLE)
assert near(pixel(window, RIGHT, MIDDLE), (0, 0, 255)), pixel(window, RIGHT, MIDDLE)
mapper.plain = False
mapper.Modified()
window.Render()
assert near(pixel(window, RIGHT, MIDDLE), (255, 0, 0)), pixel(window, RIGHT, MIDDLE)

# Outside a frame there is no current renderer or actor.
assert mapper.GetCurrentRenderer() is None and mapper.GetCurrentActor() is None

# A homogeneous triangulated mesh with point normals on an actor with no Slang
# customization of its own must not use indexed triangle drawing while the
# mapper's Slang property is active, and must switch cleanly to plain indexed
# drawing and back when the mapper drops and restores its property.
tri_mapper = CellBufferMapper()
tri_mapper.SetInputData(triangulated_plane(1))
tri_actor = vtkActor()
tri_actor.SetMapper(tri_mapper)
tri_actor.GetProperty().SetColor(1, 1, 0)
tri_actor.GetProperty().SetAmbient(1)
tri_actor.GetProperty().SetDiffuse(0)
renderer.RemoveActor(actor)
renderer.AddActor(tri_actor)
window.Render()
matched, total = count_near(window, (0, 255, 0))
assert total == SIZE * SIZE and matched == total, f"triangulated Slang mesh covered {matched}/{total} pixels"
tri_mapper.plain = True
tri_mapper.Modified()
window.Render()
matched, total = count_near(window, (255, 255, 0))
assert total == SIZE * SIZE and matched == total, f"triangulated plain WGSL mesh covered {matched}/{total} pixels"
tri_mapper.plain = False
tri_mapper.Modified()
window.Render()
matched, total = count_near(window, (0, 255, 0))
assert total == SIZE * SIZE and matched == total, f"restored triangulated Slang mesh covered {matched}/{total} pixels"

# A serializer writes the mapper as the plain WebGPU mapper it is.
try:
    from vtkmodules.vtkSerializationManager import vtkObjectManager
except ImportError:
    vtkObjectManager = None
if vtkObjectManager is not None:
    manager = vtkObjectManager()
    manager.Initialize()
    manager.RegisterObject(window)
    manager.UpdateStatesFromObjects()
    names = [json.loads(manager.GetState(i)).get("ClassName")
             for i in manager.GetAllDependencies(0)]
    assert "vtkWebGPUPolyDataMapper" in names, names
