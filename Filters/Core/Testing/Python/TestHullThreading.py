#!/usr/bin/env python
"""vtkHull must enclose its input however many threads look for the position of
its planes. With the six cube face planes among them, the hull has the same
bounds as the input."""

from vtkmodules.vtkCommonCore import vtkMinimalStandardRandomSequence, vtkPoints
from vtkmodules.vtkCommonDataModel import vtkPolyData
from vtkmodules.vtkFiltersCore import vtkHull
from vtkmodules.test import Testing


class TestHullThreading(Testing.vtkTest):
    def testBounds(self):
        random = vtkMinimalStandardRandomSequence()
        random.SetSeed(1)
        points = vtkPoints()
        for _ in range(2000):
            point = []
            for _ in range(3):
                random.Next()
                point.append(random.GetRangeValue(-1.0, 1.0))
            points.InsertNextPoint(point)
        polydata = vtkPolyData()
        polydata.SetPoints(points)

        # Threads that interfere with each other do not do so every time.
        for _ in range(50):
            hull = vtkHull()
            hull.SetInputData(polydata)
            hull.AddCubeFacePlanes()
            hull.AddRecursiveSpherePlanes(2)
            hull.Update()
            for actual, expected in zip(hull.GetOutput().GetBounds(), polydata.GetBounds()):
                self.assertAlmostEqual(actual, expected, places=5)


if __name__ == "__main__":
    Testing.main([(TestHullThreading, "test")])
