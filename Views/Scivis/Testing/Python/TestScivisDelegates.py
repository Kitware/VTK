# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Representations that draw with Python mappers and take external data, on WebGPU.

- A volume representation with a mapper delegate (a Python WebGPU volume mapper)
  draws on the WebGPU backend, which has no volume mapper of its own.
- Its input may be a vtkExternalDataObject (here a Python data object): the
  representation learns the arrays and bounds from Describe() and the ranges from
  ComputeRange(), and tells the delegate which array to draw.
- A surface representation draws an external data object as what it converts to.
"""

import unittest

from vtkmodules.util.vtkAlgorithm import VTKPythonAlgorithmBase
from vtkmodules.vtkCommonCore import (
    VTK_FLOAT,
    VTK_POLY_DATA,
    vtkFloatArray,
    vtkIdTypeArray,
    vtkObject,
    vtkObjectFactory,
)
from vtkmodules.vtkCommonDataModel import vtkDataObject, vtkSelection, vtkSelectionNode
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkRenderingCore import vtkWindowToImageFilter

VTK_SCALAR_MODE_USE_CELL_FIELD_DATA = 4  # vtkAbstractMapper.h

try:
    from vtkmodules.vtkRenderingWebGPU import vtkWebGPUConfiguration  # registers the classes too
    from vtkmodules.util.vtkWebGPUVolumeMapper import VTKPythonWebGPUVolumeMapperBase
    from vtkmodules.vtkFiltersPython import vtkPythonDataObject
except ImportError as e:  # a build without WebGPU, its Python volume mapper or FiltersPython
    MISSING = str(e)
    vtkPythonDataObject = object
    VTKPythonWebGPUVolumeMapperBase = object
else:
    MISSING = None

from vtkmodules.util.views_scivis import ScivisView, SurfaceRepresentation, VolumeRepresentation

CELLS = vtkDataObject.FIELD_ASSOCIATION_CELLS
BOUNDS = (-1.0, 1.0, -2.0, 2.0, -3.0, 3.0)


class Blob(vtkPythonDataObject):
    """Data VTK does not look into: two cell arrays, known only by what it says."""

    def __init__(self):
        self.heat = (2.0, 7.0)

    def OnShallowCopy(self, source):
        self.heat = getattr(source, "heat", self.heat)

    def OnDescribe(self, summary):
        summary.SetKind("blob")
        summary.SetBounds(*BOUNDS)
        summary.SetNumberOfElements(CELLS, 8)
        summary.AddArray("heat", CELLS, 1, VTK_FLOAT)
        summary.AddArray("cold", CELLS, 1, VTK_FLOAT)
        return True

    def OnComputeRange(self, name, association, component):
        if association != CELLS:
            return None
        return {"heat": self.heat, "cold": (-1.0, 0.0)}.get(name)

    def OnGetConvertedDataObjectType(self):
        return VTK_POLY_DATA

    def OnConvertTo(self, output):
        sphere = vtkSphereSource(radius=0.5)
        sphere.Update()
        output.ShallowCopy(sphere.GetOutput())
        return True


class BlobSource(VTKPythonAlgorithmBase):
    def __init__(self):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=0, nOutputPorts=1, outputType="Blob")

    def RequestDataObject(self, request, inInfo, outInfo):
        info = outInfo.GetInformationObject(0)
        if not isinstance(info.Get(vtkDataObject.DATA_OBJECT()), Blob):
            info.Set(vtkDataObject.DATA_OBJECT(), Blob())
        return 1

    def RequestData(self, request, inInfo, outInfo):
        return 1


class Haze(VTKPythonWebGPUVolumeMapperBase):
    """Covers the viewport with half-transparent green, and records what it was
    asked to draw. It sets no bounds: its input's Describe() gives them."""

    def __init__(self):
        VTKPythonWebGPUVolumeMapperBase.__init__(self)
        self.drawn = []
        self._image = None

    def RenderImage(self, renderer, volume):
        data = self.GetInputDataObject(0, 0)
        self.drawn.append((type(data).__name__, self.GetArrayName(), self.GetScalarMode()))
        w, h = renderer.GetSize()
        self._image = vtkFloatArray(number_of_components=4)
        self._image.SetNumberOfTuples(w * h)
        for component, value in enumerate((0.0, 0.5, 0.0, 0.5)):   # premultiplied
            self._image.FillComponent(component, value)
        self.SetImage(self._image, w, h)


def has_webgpu_device():
    """Whether this machine has a WebGPU device. A wheel may have WebGPU and run
    where there is none."""
    display = vtkObject.GetGlobalWarningDisplay()
    vtkObject.SetGlobalWarningDisplay(0)    # a missing adapter is not an error here
    try:
        return vtkWebGPUConfiguration().Initialize()
    finally:
        vtkObject.SetGlobalWarningDisplay(display)


def webgpu_view():
    view = ScivisView(background=(0.0, 0.0, 0.0))
    view.render_window.SetOffScreenRendering(True)
    view.render_window.SetSize(64, 64)
    return view


def centre(view):
    grab = vtkWindowToImageFilter(input=view.render_window)
    grab.Update()
    image = grab.GetOutput()
    w, h, _ = image.GetDimensions()
    return [image.GetScalarComponentAsDouble(w // 2, h // 2, 0, c) for c in range(3)]


@unittest.skipIf(MISSING is not None, f"not in this build: {MISSING}")
class TestDelegates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        vtkObjectFactory.SetPreferences("RenderingBackend=WebGPU")

    def setUp(self):
        self.view = webgpu_view()
        if self.view.render_window.GetRenderingBackend() != "WebGPU":
            self.skipTest("no WebGPU render window here")

    def needs_device(self):
        if not has_webgpu_device():
            self.skipTest("no WebGPU device here")

    def volume(self):
        source = BlobSource()
        representation = VolumeRepresentation()
        representation.SetInputConnection(source.GetOutputPort())
        mapper = Haze()
        representation.SetMapperDelegate(mapper)
        self.held = source        # ports do not hold their producers
        return representation, mapper

    def test_external_data_described(self):
        representation, mapper = self.volume()
        representation.Update()
        bounds = [0.0] * 6
        self.assertTrue(representation.GetBounds(bounds))
        self.assertEqual(tuple(bounds), BOUNDS)
        self.assertEqual(tuple(mapper.GetBounds()), BOUNDS)
        # The first array the data lists, unless the color array names another.
        self.assertEqual(representation.GetRenderedArrayName(), "heat")
        self.assertEqual(representation.GetRenderedFieldAssociation(), CELLS)
        value_range = [0.0, 0.0]
        self.assertTrue(representation.GetDataRange("heat", CELLS, value_range))
        self.assertEqual(value_range, [2.0, 7.0])
        self.assertFalse(representation.GetDataRange("none", CELLS, value_range))
        # The generated transfer functions span ComputeRange's range.
        self.assertEqual(representation.GetColorTransferFunction().GetRange(), (2.0, 7.0))
        representation.color_array_name = "cold"
        representation.Update()
        self.assertEqual(representation.GetRenderedArrayName(), "cold")
        self.assertEqual(representation.GetColorTransferFunction().GetRange(), (-1.0, 0.0))

    def test_the_delegate_draws_on_webgpu(self):
        self.needs_device()
        representation, mapper = self.volume()
        self.view.AddRepresentation(representation)
        self.view.ResetCamera()
        self.view.render_window.Render()
        self.assertTrue(mapper.drawn)
        kind, array, mode = mapper.drawn[-1]
        self.assertEqual(kind, "Blob")              # the external data, as it is
        self.assertEqual(array, "heat")
        self.assertEqual(mode, VTK_SCALAR_MODE_USE_CELL_FIELD_DATA)
        r, g, b = (int(v) for v in centre(self.view))
        # Half-transparent green over the view's dark background.
        self.assertGreater(g, 110)
        self.assertGreater(g - max(r, b), 90)

    def test_clearing_an_attached_delegate(self):
        representation, mapper = self.volume()
        self.view.AddRepresentation(representation)
        errors = []
        representation.AddObserver("ErrorEvent", lambda obj, event: errors.append(event))
        representation.SetMapperDelegate(None)
        self.assertEqual(errors, ["ErrorEvent"])
        self.assertIs(representation.GetVolume().GetMapper(), mapper)
        self.view.RemoveRepresentation(representation)
        representation.SetMapperDelegate(None)
        self.assertIsNone(representation.GetMapperDelegate())

    def test_without_a_delegate_volumes_are_refused_on_webgpu(self):
        representation, _ = self.volume()
        representation.SetMapperDelegate(None)
        errors = []
        representation.AddObserver("ErrorEvent", lambda obj, event: errors.append(event))
        self.view.AddRepresentation(representation)
        self.assertFalse(self.view.IsRepresentationPresent(representation))
        self.assertEqual(errors, ["ErrorEvent"])

    def test_a_surface_draws_what_external_data_converts_to(self):
        self.needs_device()
        source = BlobSource()
        representation = SurfaceRepresentation(color=(1.0, 1.0, 1.0))
        representation.SetInputConnection(source.GetOutputPort())
        self.view.AddRepresentation(representation)
        self.view.ResetCamera()
        self.view.render_window.Render()
        bounds = [0.0] * 6
        self.assertTrue(representation.GetBounds(bounds))
        for value, expected in zip(bounds, [-0.5, 0.5] * 3):
            self.assertAlmostEqual(value, expected, delta=0.02)
        self.assertGreater(max(centre(self.view)), 100)

        # A hardware pick on a cell of the converted sphere.
        ids = vtkIdTypeArray()
        ids.InsertNextValue(0)
        node = vtkSelectionNode()
        node.SetFieldType(vtkSelectionNode.CELL)
        node.SetContentType(vtkSelectionNode.INDICES)
        node.GetProperties().Set(vtkSelectionNode.PROP(), representation.GetActor())
        node.SetSelectionList(ids)
        selection = vtkSelection()
        selection.AddNode(node)
        representation.Select(self.view, selection)
        self.assertTrue(representation.GetSelectionActor().GetVisibility())


if __name__ == "__main__":
    unittest.main()
