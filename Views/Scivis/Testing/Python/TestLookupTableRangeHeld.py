# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""An array's color map range, held by the application or spanned by the view.

The view spans the table of an array it colors by over the data drawn; while the
application holds the range (vtkLookupTableManager::SetRangeHeld), the table keeps
the range the application gave it, across renders and new data; released, the view
spans the data again.
"""

import unittest

from vtkmodules.vtkFiltersCore import vtkElevationFilter
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.util.views_scivis import ScivisView, SurfaceRepresentation

import vtkmodules.vtkRenderingOpenGL2  # noqa: F401  registers the rendering classes


class TestLookupTableRangeHeld(unittest.TestCase):
    def setUp(self):
        self.sphere = vtkSphereSource()
        self.elevation = vtkElevationFilter(low_point=(0, 0, -0.5), high_point=(0, 0, 0.5))
        self.elevation.SetInputConnection(self.sphere.GetOutputPort())
        self.rep = SurfaceRepresentation(color_array_name="Elevation")
        self.rep.SetInputConnection(self.elevation.GetOutputPort())
        self.view = ScivisView()
        self.view.render_window.SetOffScreenRendering(True)
        self.view += self.rep
        self.view.Render()
        self.manager = self.view.GetLookupTableManager()
        self.table = self.manager.GetLookupTable("Elevation")

    def range(self):
        return tuple(round(v, 6) for v in self.table.GetRange())

    def test_the_view_spans_the_data(self):
        self.assertEqual(self.range(), (0.0, 1.0))
        self.assertFalse(self.manager.GetRangeHeld("Elevation"))

    def test_a_held_range_stays_across_renders_and_new_data(self):
        self.manager.SetRangeHeld("Elevation", True)
        self.table.SetRange(0.25, 0.5)
        self.view.Render()
        self.assertEqual(self.range(), (0.25, 0.5))
        self.elevation.SetHighPoint(0, 0, 0.0)          # values now 0 to 2
        self.view.Render()
        self.assertEqual(self.range(), (0.25, 0.5))
        self.assertIs(self.rep.GetColorMap(), self.table)

    def test_released_the_view_spans_the_data_again(self):
        self.manager.SetRangeHeld("Elevation", True)
        self.table.SetRange(0.25, 0.5)
        self.view.Render()
        self.manager.SetRangeHeld("Elevation", False)
        self.view.Render()
        self.assertEqual(self.range(), (0.0, 1.0))      # the data, not the union with the held range

    def test_holding_is_per_name_and_survives_a_new_table(self):
        self.manager.SetRangeHeld("Elevation", True)
        self.assertFalse(self.manager.GetRangeHeld("Other"))
        self.manager.SetLookupTable("Elevation", None)
        self.assertTrue(self.manager.GetRangeHeld("Elevation"))
        self.manager.SetRangeHeld("", True)             # ignored
        self.assertFalse(self.manager.GetRangeHeld(""))


if __name__ == "__main__":
    unittest.main()
