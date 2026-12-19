# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""A lasso (vtkScivisSelector::SelectPolygon, the view's lasso mode) and a selection's
highlight on a volume representation.

The view is drawn before each pick: the selector reads what the window drew.
"""

import unittest

from vtkmodules.vtkCommonCore import vtkIdTypeArray, vtkIntArray, vtkObject
from vtkmodules.vtkCommonDataModel import vtkSelection, vtkSelectionNode
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkImagingCore import vtkRTAnalyticSource
from vtkmodules.vtkViewsScivis import (vtkScivisView, vtkSurfaceRepresentation,
                                       vtkVolumeRepresentation)

import vtkmodules.vtkInteractionStyle  # noqa: F401
import vtkmodules.vtkRenderingOpenGL2  # noqa: F401  registers the rendering classes
import vtkmodules.vtkRenderingVolumeOpenGL2  # noqa: F401


def polygon(corners):
    points = vtkIntArray()
    points.SetNumberOfComponents(2)
    for x, y in corners:
        points.InsertNextTuple2(x, y)
    return points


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
        self.view.SetWindowSize(300, 300)
        self.view.AddRepresentation(self.rep)
        self.view.ResetCamera()
        self.view.Render()

    def test_a_frustum_is_highlighted(self):
        selector = self.view.GetSelector()
        selector.SetModeToFrustum()
        selector.SelectRegion(100, 100, 200, 200)
        sel = self.rep.GetCurrentSelection()
        self.assertEqual(sel.GetNode(0).GetContentType(), vtkSelectionNode.FRUSTUM)
        self.assertTrue(self.rep.GetSelectionActor().GetVisibility())
        selector.Clear()
        self.assertFalse(self.rep.GetSelectionActor().GetVisibility())

    def test_highlight_follows_selection_and_visibility(self):
        selector = self.view.GetSelector()
        selector.SetModeToFrustum()
        selector.SelectRegion(100, 100, 200, 200)
        actor = self.rep.GetSelectionActor()
        self.rep.Select(self.view, vtkSelection(), True)
        self.assertEqual(self.rep.GetCurrentSelection().GetNumberOfNodes(), 1)
        self.assertTrue(actor.GetVisibility())

        self.rep.SetVisibility(False)
        self.assertFalse(actor.GetVisibility())
        selector.SelectRegion(120, 120, 180, 180, True)
        self.assertEqual(self.rep.GetCurrentSelection().GetNumberOfNodes(), 2)
        self.assertFalse(actor.GetVisibility())
        self.rep.SetVisibility(True)
        self.assertTrue(actor.GetVisibility())
        self.rep.SetVisibility(False)
        selector.Clear()
        self.rep.SetVisibility(True)
        self.assertFalse(actor.GetVisibility())

    def test_a_surface_pick_selects_nothing_in_a_volume(self):
        self.view.GetSelector().SelectRegion(100, 100, 200, 200)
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
        ids = vtkIdTypeArray()
        ids.InsertNextValue(center)
        node = vtkSelectionNode()
        node.SetContentType(vtkSelectionNode.INDICES)
        node.SetFieldType(vtkSelectionNode.CELL)
        node.SetSelectionList(ids)
        sel = vtkSelection()
        sel.AddNode(node)
        rep.Select(view, sel)
        current = rep.GetCurrentSelection()
        self.assertEqual(current.GetNumberOfNodes(), 1)
        self.assertEqual(current.GetNode(0).GetSelectionList().GetValue(0), center)
        self.assertTrue(rep.GetSelectionActor().GetVisibility())


if __name__ == "__main__":
    unittest.main()
