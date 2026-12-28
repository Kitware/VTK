# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""vtkPointLabelRepresentation: a label at each point of its input, facing the
viewer: a string array's strings, a numeric array through a format, or the ids."""

import unittest

from vtkmodules.vtkCommonCore import (vtkDoubleArray, vtkPoints, vtkStringArray,
                                      vtkUnsignedCharArray)
from vtkmodules.vtkCommonDataModel import vtkPolyData
from vtkmodules.util.views_scivis import PointLabelRepresentation, ScivisView

import vtkmodules.vtkRenderingFreeType  # noqa: F401  draws the text
import vtkmodules.vtkRenderingOpenGL2  # noqa: F401  registers the rendering classes


def points_with_arrays():
    points = vtkPoints()
    for x in (0.0, 1.0, 2.0):
        points.InsertNextPoint(x, 0.0, 0.0)
    data = vtkPolyData()
    data.SetPoints(points)
    names = vtkStringArray()
    names.SetName("name")
    for n in ("one", "two", "three"):
        names.InsertNextValue(n)
    values = vtkDoubleArray()
    values.SetName("value")
    for v in (0.5, 1.25, 2.0):
        values.InsertNextValue(v)
    codes = vtkUnsignedCharArray()
    codes.SetName("code")
    for c in (65, 66, 200):
        codes.InsertNextValue(c)
    data.GetPointData().AddArray(codes)
    data.GetPointData().AddArray(names)
    data.GetPointData().AddArray(values)
    return data


def label_actor(view):
    """The 2D actor drawing labels in the view's scene renderer, or None."""
    props = view.GetRenderer().GetViewProps()
    for i in range(props.GetNumberOfItems()):
        prop = props.GetItemAsObject(i)
        mapper = prop.GetMapper() if hasattr(prop, "GetMapper") else None
        if mapper is not None and mapper.IsA("vtkLabeledDataMapper"):
            return prop
    return None


class TestPointLabelRepresentation(unittest.TestCase):
    def setUp(self):
        self.labels = PointLabelRepresentation(font_size=20, color="white")
        self.labels.SetInputDataObject(points_with_arrays())
        self.view = ScivisView()
        self.view.render_window.SetOffScreenRendering(True)
        self.view += self.labels

    def texts(self):
        self.view.Render()
        mapper = label_actor(self.view).GetMapper()
        return [mapper.GetLabelText(i) for i in range(mapper.GetNumberOfLabels())]

    def test_ids_by_default(self):
        self.assertEqual(self.texts(), ["0", "1", "2"])

    def test_a_string_array(self):
        self.labels.label_array_name = "name"
        self.assertEqual(self.texts(), ["one", "two", "three"])

    def test_a_numeric_array_through_a_format(self):
        self.labels.label_array_name = "value"
        self.labels.label_format = "%.1f"
        self.assertEqual(self.texts(), ["0.5", "1.2", "2.0"])

    def test_numbers_without_a_format(self):
        self.labels.label_array_name = "value"
        self.assertEqual(self.texts(), ["0.5", "1.25", "2"])
        self.labels.label_array_name = "code"           # numbers, not characters
        self.assertEqual(self.texts(), ["65", "66", "200"])
        self.labels.label_array_name = "name"
        self.assertEqual(self.texts(), ["one", "two", "three"])

    def test_how_it_looks_and_hiding(self):
        self.assertEqual(self.labels.font_size, 20)
        self.assertEqual(tuple(self.labels.color), (1.0, 1.0, 1.0))
        self.labels.visibility = False
        self.view.Render()
        self.assertFalse(label_actor(self.view).GetVisibility())

    def test_removed_from_the_view(self):
        self.assertIsNotNone(label_actor(self.view))
        self.view -= self.labels
        self.assertIsNone(label_actor(self.view))


if __name__ == "__main__":
    unittest.main()
