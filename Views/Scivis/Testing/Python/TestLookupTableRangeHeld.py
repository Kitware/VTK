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



class TestColorMaps(unittest.TestCase):
    """ScivisView.color_maps: the color maps the application sets, as a list."""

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

    def table(self):
        return self.manager.GetLookupTable("Elevation")

    def test_a_range_and_a_scheme(self):
        self.view.color_maps = [{"array": "Elevation", "range": [0.2, 0.4],
                                 "scheme": "Brewer Sequential Blue-Green (9)"}]
        self.view.Render()
        self.assertEqual(tuple(round(v, 6) for v in self.table().GetRange()), (0.2, 0.4))
        self.assertTrue(self.manager.GetRangeHeld("Elevation"))
        self.assertIs(self.rep.GetColorMap(), self.table())
        self.assertEqual(self.view.color_maps[0]["scheme"], "Brewer Sequential Blue-Green (9)")

    def test_without_a_range_the_view_spans_the_data(self):
        self.view.color_maps = [{"array": "Elevation", "reverse": True}]
        self.view.Render()
        self.assertFalse(self.manager.GetRangeHeld("Elevation"))
        self.assertEqual(tuple(round(v, 6) for v in self.table().GetRange()), (0.0, 1.0))
        low, high = self.table().GetTableValue(0), self.table().GetTableValue(255)
        self.assertNotEqual(low, high)

    def test_an_array_left_out_gets_the_default_back(self):
        self.view.color_maps = [{"array": "Elevation", "range": [0.2, 0.4]}]
        self.view.Render()
        self.view.color_maps = []
        self.view.Render()
        self.assertFalse(self.manager.GetRangeHeld("Elevation"))
        self.assertEqual(tuple(round(v, 6) for v in self.table().GetRange()), (0.0, 1.0))
        self.assertEqual(self.view.color_maps, [])

    def test_paraviews_preset_names(self):
        # Cool to Warm: Moreland's diverging map, blue through grey to red.
        for asked in ("Cool to Warm", "cool to warm", "coolwarm", "CoolToWarm"):
            self.view.color_maps = [{"array": "Elevation", "scheme": asked}]
            self.assertEqual(self.view.color_maps[0]["scheme"], "Cool to Warm")
        self.view.Render()
        table = self.table()
        low, mid, high = (table.GetTableValue(i) for i in (0, 128, 255))
        self.assertGreater(low[2], low[0])                  # blue end
        self.assertGreater(high[0], high[2])                # red end
        self.assertAlmostEqual(mid[0], mid[2], delta=0.05)  # grey in the middle
        for asked, name in (("viridis", "Viridis (matplotlib)"), ("Jet", "Jet"),
                            ("grey", "Grayscale"), ("Black Body Radiation",
                                                    "Black-Body Radiation")):
            self.view.color_maps = [{"array": "Elevation", "scheme": asked}]
            self.assertEqual(self.view.color_maps[0]["scheme"], name)
        self.view.color_maps = [{"array": "Elevation", "scheme": "Grayscale", "reverse": True}]
        self.view.Render()
        self.assertEqual(tuple(round(v, 3) for v in self.table().GetTableValue(0)[:3]),
                         (1.0, 1.0, 1.0))

    def test_refused(self):
        for bad, match in [([{"range": [0, 1]}], "needs 'array'"),
                           ([{"array": "E", "range": [1, 0]}], "low < high"),
                           ([{"array": "E", "range": [0, 1], "log": True}], "positive"),
                           ([{"array": "E", "scheme": "Viridiz"}], "no scheme"),
                           ([{"array": "E", "colour": 1}], "has no"),
                           ([{"array": "E"}, {"array": "E"}], "twice")]:
            with self.assertRaisesRegex(ValueError, match):
                self.view.color_maps = bad
        self.assertEqual(self.view.color_maps, [])


if __name__ == "__main__":
    unittest.main()
