#!/usr/bin/env python
"""Input arrays by role: filters declare the arrays they read, and the arrays
are chosen by role name -- through vtkAlgorithm's SetInputArray() family and,
in Python, the input_arrays mapping -- with the same effect as
SetInputArrayToProcess() at the role's index."""

from vtkmodules.vtkCommonCore import vtkDoubleArray
from vtkmodules.vtkCommonDataModel import vtkDataObject, vtkPolyData
from vtkmodules.vtkCommonCore import vtkPoints
from vtkmodules.vtkFiltersCore import (
    vtkContourFilter,
    vtkGlyph3D,
    vtkThreshold,
    vtkThresholdPoints,
)
from vtkmodules.vtkFiltersSources import vtkConeSource
from vtkmodules.test import Testing

POINTS = vtkDataObject.FIELD_ASSOCIATION_POINTS
POINTS_THEN_CELLS = vtkDataObject.FIELD_ASSOCIATION_POINTS_THEN_CELLS


def two_points():
    """Two points with two vector fields: "up" (active) and "side"."""
    points = vtkPoints()
    points.InsertNextPoint(0, 0, 0)
    points.InsertNextPoint(5, 0, 0)
    data = vtkPolyData()
    data.SetPoints(points)
    for name, vector in (("up", (0, 0, 1)), ("side", (1, 0, 0))):
        array = vtkDoubleArray()
        array.SetName(name)
        array.SetNumberOfComponents(3)
        array.InsertNextTuple(vector)
        array.InsertNextTuple(vector)
        data.GetPointData().AddArray(array)
    data.GetPointData().SetActiveVectors("up")
    return data


def glyph_extent(glyph):
    """The extent of the first glyph along x and z."""
    glyph.Update()
    out = glyph.GetOutput()
    xs = [out.GetPoint(i)[0] for i in range(out.GetNumberOfPoints()) if out.GetPoint(i)[0] < 2.5]
    zs = [out.GetPoint(i)[2] for i in range(out.GetNumberOfPoints()) if out.GetPoint(i)[0] < 2.5]
    return max(xs) - min(xs), max(zs) - min(zs)


class TestInputArrayRoles(Testing.vtkTest):
    def testRolesAreDeclared(self):
        glyph = vtkGlyph3D()
        self.assertEqual(glyph.GetNumberOfInputArrayRoles(), 4)
        self.assertEqual(list(glyph.input_arrays),
                         ["scale", "orientation", "normals", "color"])
        self.assertIn("orient", glyph.input_arrays.describe()["orientation"])
        # Defaults apply until something is chosen: the active attributes.
        self.assertEqual(dict(glyph.input_arrays), dict.fromkeys(glyph.input_arrays))
        self.assertEqual(list(vtkContourFilter().input_arrays), ["scalars"])

    def testSetByRoleIsSetByIndex(self):
        glyph = vtkGlyph3D()
        glyph.SetInputArray("orientation", "side")
        info = glyph.GetInputArrayInformation(1)
        self.assertEqual(info.Get(vtkDataObject.FIELD_NAME()), "side")
        self.assertEqual(info.Get(vtkDataObject.FIELD_ASSOCIATION()), POINTS_THEN_CELLS)
        self.assertEqual(glyph.GetInputArrayName("orientation"), "side")
        # And the other way round: an index set directly reads back by role.
        glyph.SetInputArrayToProcess(0, 0, 0, POINTS, "up")
        self.assertEqual(glyph.input_arrays["scale"], ("up", "points"))

    def testTheChoiceIsUsed(self):
        glyph = vtkGlyph3D()
        glyph.SetInputData(two_points())
        cone = vtkConeSource()
        cone.SetHeight(2.0)
        cone.SetRadius(0.1)
        glyph.SetSourceConnection(cone.GetOutputPort())
        glyph.SetVectorModeToUseVector()
        glyph.ScalingOff()
        # The cone points along x; oriented by "up" it stands along z.
        x, z = glyph_extent(glyph)
        self.assertGreater(z, x)
        glyph.input_arrays["orientation"] = "side"
        x, z = glyph_extent(glyph)
        self.assertGreater(x, z)
        del glyph.input_arrays["orientation"]
        x, z = glyph_extent(glyph)
        self.assertGreater(z, x)

    def testMapping(self):
        glyph = vtkGlyph3D()
        glyph.input_arrays["color"] = ("Temp", "cells")
        self.assertEqual(glyph.input_arrays["color"], ("Temp", "cells"))
        self.assertEqual(glyph.GetInputArrayAssociation("color"),
                         vtkDataObject.FIELD_ASSOCIATION_CELLS)
        # Assigning sets the roles given and resets the rest.
        glyph.input_arrays = {"scale": "Pres"}
        self.assertEqual(dict(glyph.input_arrays),
                         {"scale": "Pres", "orientation": None, "normals": None,
                          "color": None})
        # None is the default, as del is.
        glyph.input_arrays["scale"] = None
        self.assertIsNone(glyph.GetInputArrayName("scale"))
        # Constructor keywords take the mapping too.
        threshold = vtkThreshold(input_arrays={"scalars": "Temp"})
        self.assertEqual(threshold.input_arrays["scalars"], "Temp")

    def testResetRestoresTheDeclaredDefault(self):
        threshold = vtkThreshold()
        before = threshold.GetMTime()
        threshold.ResetInputArray("scalars")
        self.assertEqual(threshold.GetMTime(), before, "resetting the default modified")
        threshold.SetInputArray("scalars", "Temp")
        self.assertGreater(threshold.GetMTime(), before)
        modified = threshold.GetMTime()
        threshold.SetInputArray("scalars", "Temp")
        self.assertEqual(threshold.GetMTime(), modified, "setting the same array modified")
        threshold.ResetInputArray("scalars")
        info = threshold.GetInputArrayInformation(0)
        self.assertFalse(info.Has(vtkDataObject.FIELD_NAME()))
        self.assertEqual(info.Get(vtkDataObject.FIELD_ATTRIBUTE_TYPE()), 0)  # SCALARS

    def testUnknownRoles(self):
        glyph = vtkGlyph3D()
        with self.assertRaises(KeyError) as raised:
            glyph.input_arrays["velocity"] = "V"
        self.assertIn("orientation", str(raised.exception))
        with self.assertRaises(ValueError):
            glyph.input_arrays["scale"] = ("Temp", "nowhere")

    def testUndeclaredFiltersTakeIndices(self):
        points = vtkThresholdPoints()
        self.assertEqual(len(points.input_arrays), 0)
        points.input_arrays[0] = "Temp"
        self.assertEqual(points.input_arrays[0], "Temp")
        self.assertEqual(
            points.GetInputArrayInformation(0).Get(vtkDataObject.FIELD_NAME()), "Temp")
        with self.assertRaises(KeyError):
            del points.input_arrays[0]

    def testContourFilterKeepsItsOwnSetInputArray(self):
        contour = vtkContourFilter()
        contour.SetInputArray("Temp")
        self.assertEqual(contour.GetInputArrayName("scalars"), "Temp")
        contour.SetInputArray("scalars", "Pres")
        self.assertEqual(contour.input_arrays["scalars"], "Pres")


if __name__ == "__main__":
    Testing.main([(TestInputArrayRoles, "test")])
