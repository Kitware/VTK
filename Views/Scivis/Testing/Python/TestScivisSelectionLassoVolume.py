# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""A lasso (vtkScivisSelector::SelectPolygon, the view's lasso mode) and a selection's
highlight on a volume representation.

The view is drawn before each pick, but for the one that tests that it need not be.
"""

import unittest

from vtkmodules.vtkCommonCore import vtkDoubleArray, vtkIdTypeArray, vtkIntArray, vtkObject
from vtkmodules.vtkCommonDataModel import (vtkPartitionedDataSet, vtkRectilinearGrid,
                                           vtkSelection, vtkSelectionNode)
from vtkmodules.vtkFiltersExtraction import vtkExtractSelection
from vtkmodules.vtkFiltersGeometry import vtkGeometryFilter
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkImagingCore import vtkRTAnalyticSource
from vtkmodules.vtkViewsScivis import (vtkScivisView, vtkSurfaceRepresentation,
                                       vtkVolumeRepresentation)

import vtkmodules.vtkInteractionStyle  # noqa: F401
import vtkmodules.vtkRenderingOpenGL2  # noqa: F401  registers the rendering classes
from vtkmodules.vtkRenderingVolumeOpenGL2 import vtkMultiBlockVolumeMapper

try:
    from vtkmodules.vtkFiltersPython import vtkPythonDataObject
except ImportError:
    vtkPythonDataObject = None

# Small: a frame of a volume takes seconds to draw in software.
VOLUME_WINDOW = (30, 30)


def polygon(corners):
    points = vtkIntArray()
    points.SetNumberOfComponents(2)
    for x, y in corners:
        points.InsertNextTuple2(x, y)
    return points


def ids_selection(ids, field=vtkSelectionNode.CELL):
    """A selection of the input's own ids."""
    array = vtkIdTypeArray()
    for i in ids:
        array.InsertNextValue(i)
    node = vtkSelectionNode()
    node.SetContentType(vtkSelectionNode.INDICES)
    node.SetFieldType(field)
    node.SetSelectionList(array)
    selection = vtkSelection()
    selection.AddNode(node)
    return selection


class TestLasso(unittest.TestCase):
    def setUp(self):
        self.sphere = vtkSphereSource(theta_resolution=32, phi_resolution=32)
        self.rep = vtkSurfaceRepresentation()
        self.rep.SetInputConnection(self.sphere.GetOutputPort())
        self.view = vtkScivisView()
        self.view.GetRenderWindow().SetOffScreenRendering(True)
        self.view.SetWindowSize(400, 400)
        self.view.AddRepresentation(self.rep)
        self.view.ResetCamera()
        self.view.Render()

    def selected(self):
        sel = self.rep.GetCurrentSelection()
        if sel is None or sel.GetNumberOfNodes() == 0:
            return 0
        return sum(sel.GetNode(i).GetSelectionList().GetNumberOfTuples()
                   for i in range(sel.GetNumberOfNodes()))

    def test_a_triangle_selects_less_than_its_bounding_box(self):
        triangle = [(150, 150), (250, 150), (150, 250)]
        self.view.GetSelector().SelectPolygon(polygon(triangle))
        in_triangle = self.selected()
        self.view.Render()
        self.view.GetSelector().SelectRegion(150, 150, 250, 250)
        in_box = self.selected()
        self.assertGreater(in_triangle, 0)
        self.assertLess(in_triangle, in_box)
        self.assertTrue(self.rep.GetSelectionActor().GetVisibility())

    def test_a_lasso_before_the_first_render(self):
        self.sphere.SetCenter(100.0, 0.0, 0.0)          # seen once the camera is fitted
        rep = vtkSurfaceRepresentation()
        rep.SetInputConnection(self.sphere.GetOutputPort())
        view = vtkScivisView()
        view.GetRenderWindow().SetOffScreenRendering(True)
        view.SetWindowSize(300, 300)
        view.AddRepresentation(rep)
        view.GetSelector().SelectPolygon(polygon([(130, 130), (170, 130), (150, 170)]))
        self.assertEqual(rep.GetCurrentSelection().GetNumberOfNodes(), 1)

    def test_too_few_corners_select_nothing(self):
        vtkObject.GlobalWarningDisplayOff()             # the refusal is the point
        try:
            self.view.GetSelector().SelectPolygon(polygon([(1, 1), (2, 2)]))
        finally:
            vtkObject.GlobalWarningDisplayOn()
        self.assertEqual(self.selected(), 0)

    def test_the_lasso_mode(self):
        self.view.SetInteractionModeToLasso()
        self.assertEqual(self.view.GetInteractionMode(), vtkScivisView.INTERACTION_MODE_LASSO)
        self.view.SetInteractionModeTo3D()
        self.assertEqual(self.view.GetInteractionMode(), vtkScivisView.INTERACTION_MODE_3D)


class TestVolumeHighlight(unittest.TestCase):
    def setUp(self):
        self.wavelet = vtkRTAnalyticSource(whole_extent=(-10, 10, -10, 10, -10, 10))
        self.rep = vtkVolumeRepresentation(color_array_name="RTData")
        self.rep.SetInputConnection(self.wavelet.GetOutputPort())
        self.view = vtkScivisView()
        self.view.GetRenderWindow().SetOffScreenRendering(True)
        self.view.SetWindowSize(*VOLUME_WINDOW)
        self.view.AddRepresentation(self.rep)
        self.view.ResetCamera()
        self.view.Render()

    def test_a_frustum_is_highlighted(self):
        selector = self.view.GetSelector()
        selector.SetModeToFrustum()
        selector.SelectRegion(10, 10, 20, 20)
        sel = self.rep.GetCurrentSelection()
        self.assertEqual(sel.GetNode(0).GetContentType(), vtkSelectionNode.FRUSTUM)
        self.assertTrue(self.rep.GetSelectionActor().GetVisibility())
        selector.Clear()
        self.assertFalse(self.rep.GetSelectionActor().GetVisibility())

    def test_highlight_follows_selection_and_visibility(self):
        selector = self.view.GetSelector()
        selector.SetModeToFrustum()
        selector.SelectRegion(10, 10, 20, 20)
        actor = self.rep.GetSelectionActor()
        self.rep.Select(self.view, vtkSelection(), True)
        self.assertEqual(self.rep.GetCurrentSelection().GetNumberOfNodes(), 1)
        self.assertTrue(actor.GetVisibility())

        self.rep.SetVisibility(False)
        self.assertFalse(actor.GetVisibility())
        selector.SelectRegion(12, 12, 18, 18, True)
        self.assertEqual(self.rep.GetCurrentSelection().GetNumberOfNodes(), 2)
        self.assertFalse(actor.GetVisibility())
        self.rep.SetVisibility(True)
        self.assertTrue(actor.GetVisibility())
        self.rep.SetVisibility(False)
        selector.Clear()
        self.rep.SetVisibility(True)
        self.assertFalse(actor.GetVisibility())

    def highlight(self):
        """The highlight's cell count and bounds."""
        actor = self.rep.GetSelectionActor()
        surface = actor.GetMapper().GetInputDataObject(0, 0)
        return surface.GetNumberOfCells(), actor.GetBounds()

    def extracted(self, data, selection):
        """The outer surface of the selected cells, extracted."""
        extract = vtkExtractSelection()
        extract.SetInputData(0, data)
        extract.SetInputData(1, selection)
        surface = vtkGeometryFilter()
        surface.SetInputConnection(extract.GetOutputPort())
        surface.Update()
        return surface.GetOutput().GetNumberOfCells(), surface.GetOutput().GetBounds()

    def test_the_highlight_is_the_surface_of_the_selected_cells(self):
        image = self.wavelet.GetOutput()
        grid = vtkRectilinearGrid()
        grid.SetExtent(image.GetExtent())
        for axis, set_axis in enumerate((grid.SetXCoordinates, grid.SetYCoordinates,
                                         grid.SetZCoordinates)):
            coordinates = vtkDoubleArray()
            for i in range(image.GetDimensions()[axis]):
                coordinates.InsertNextValue(i * i)
            set_axis(coordinates)
        grid.GetPointData().ShallowCopy(image.GetPointData())
        # two cells that touch, one apart, one on the boundary
        cells = ids_selection((4210, 4211, 5000, 0))
        for data in (image, grid):
            with self.subTest(type(data).__name__):
                self.rep.SetInputDataObject(data)
                self.view.Render()
                self.rep.Select(self.view, cells)
                self.assertTrue(self.rep.GetSelectionActor().GetVisibility())
                self.assertEqual(self.highlight(), self.extracted(data, cells))
                # the volume's own data are left as they were
                self.assertIsNone(data.GetCellData().GetArray("vtkGhostType"))
                # the cells are hidden, not copied: the input's type is kept
                self.assertEqual(self.highlight()[0], 3 * 6 + 4)

    def test_the_highlight_in_partitions(self):
        parts = vtkPartitionedDataSet()
        for i, extent in enumerate(((-10, 0, -10, 10, -10, 10), (0, 10, -10, 10, -10, 10))):
            source = vtkRTAnalyticSource(whole_extent=extent)
            source.Update()
            parts.SetPartition(i, source.GetOutput())
        self.rep.SetMapperDelegate(vtkMultiBlockVolumeMapper())
        self.rep.SetInputDataObject(parts)
        self.view.Render()
        cells = ids_selection((0,))
        cells.GetNode(0).GetProperties().Set(vtkSelectionNode.COMPOSITE_INDEX(), 2)
        self.rep.Select(self.view, cells)
        self.assertTrue(self.rep.GetSelectionActor().GetVisibility())
        self.assertEqual(self.rep.GetSelectionActor().GetBounds(),
                         (0.0, 1.0, -10.0, -9.0, -10.0, -9.0))

    def test_a_selection_of_points(self):
        self.rep.Select(self.view, ids_selection((0, 5), vtkSelectionNode.POINT))
        self.assertEqual(self.rep.GetSelectionActor().GetBounds(),
                         (-10.0, -5.0, -10.0, -10.0, -10.0, -10.0))

    def test_nothing_to_highlight(self):
        self.rep.Select(self.view, ids_selection((10 ** 6,)))
        self.assertFalse(self.rep.GetSelectionActor().GetVisibility())

    def test_a_surface_pick_selects_nothing_in_a_volume(self):
        self.view.GetSelector().SelectRegion(10, 10, 20, 20)
        sel = self.rep.GetCurrentSelection()
        self.assertTrue(sel is None or sel.GetNumberOfNodes() == 0)
        self.assertFalse(self.rep.GetSelectionActor().GetVisibility())


class TestSelectById(unittest.TestCase):
    """A selection of the input's ids (no prop named: a spreadsheet's row, say) is
    taken as it is, not as ids of the surface drawn."""

    def test_an_interior_cell_by_its_id(self):
        wavelet = vtkRTAnalyticSource(whole_extent=[-5, 5, -5, 5, -5, 5])
        rep = vtkSurfaceRepresentation()
        rep.SetInputConnection(wavelet.GetOutputPort())
        view = vtkScivisView()
        view.GetRenderWindow().SetOffScreenRendering(True)
        view.SetWindowSize(200, 200)
        view.AddRepresentation(rep)
        view.ResetCamera()
        view.Render()
        center = 5 + 10 * (5 + 10 * 5)              # cell (5, 5, 5), inside
        rep.Select(view, ids_selection((center,)))
        current = rep.GetCurrentSelection()
        self.assertEqual(current.GetNumberOfNodes(), 1)
        self.assertEqual(current.GetNode(0).GetSelectionList().GetValue(0), center)
        self.assertTrue(rep.GetSelectionActor().GetVisibility())


class TestHighlightFollowsTheInput(unittest.TestCase):
    """The highlight is made again when the input changes, a time step say."""

    def check(self, rep):
        wavelet = vtkRTAnalyticSource(whole_extent=(-10, 10, -10, 10, -10, 10))
        rep.SetInputConnection(wavelet.GetOutputPort())
        view = vtkScivisView()
        view.GetRenderWindow().SetOffScreenRendering(True)
        view.SetWindowSize(*VOLUME_WINDOW)
        view.AddRepresentation(rep)
        view.ResetCamera()
        view.Render()
        selector = view.GetSelector()
        selector.SetModeToFrustum()
        selector.SelectRegion(10, 10, 20, 20)
        actor = rep.GetSelectionActor()
        self.assertEqual(actor.GetBounds()[4:], (-10.0, 10.0))

        wavelet.SetWholeExtent(-10, 10, -10, 10, -10, 0)
        view.Render()
        self.assertEqual(actor.GetBounds()[4:], (-10.0, 0.0))

        # something else that changes leaves it alone, hidden by hand or not
        actor.VisibilityOff()
        rep.Modified()
        view.Render()
        self.assertFalse(actor.GetVisibility())

        # a cleared selection does not come back with the next change
        selector.Clear()
        wavelet.SetWholeExtent(-10, 10, -10, 10, -10, 5)
        view.Render()
        self.assertFalse(actor.GetVisibility())

    def test_surface(self):
        self.check(vtkSurfaceRepresentation())

    def test_volume(self):
        self.check(vtkVolumeRepresentation(color_array_name="RTData"))


@unittest.skipIf(vtkPythonDataObject is None, "vtkFiltersPython not available")
class TestExternalInputWithoutADelegate(unittest.TestCase):
    def test_nothing_is_drawn_until_a_dataset_is_back(self):
        class Blob(vtkPythonDataObject):
            def OnDescribe(self, summary):
                summary.SetKind("blob")
                return True

        wavelet = vtkRTAnalyticSource(whole_extent=(-5, 5, -5, 5, -5, 5))
        rep = vtkVolumeRepresentation()
        rep.SetInputConnection(wavelet.GetOutputPort())
        view = vtkScivisView()
        view.GetRenderWindow().SetOffScreenRendering(True)
        view.SetWindowSize(*VOLUME_WINDOW)
        view.AddRepresentation(rep)
        view.Render()
        self.assertTrue(rep.GetVolume().GetVisibility())

        blob = Blob()
        rep.SetInputDataObject(blob)
        view.Render()                       # an error printed here fails the test
        self.assertFalse(rep.GetVolume().GetVisibility())
        self.assertTrue(rep.GetVisibility())        # what was asked for

        rep.SetInputConnection(wavelet.GetOutputPort())
        view.Render()
        self.assertTrue(rep.GetVolume().GetVisibility())


if __name__ == "__main__":
    unittest.main()
