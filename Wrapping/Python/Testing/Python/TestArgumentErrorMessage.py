#!/usr/bin/env python
"""A wrong argument names the method, the argument, and what was wrong with
it, as Python reported it."""

from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.test import Testing


class TestArgumentErrorMessage(Testing.vtkTest):
    def testReasonIsKept(self):
        sphere = vtkSphereSource()
        with self.assertRaisesRegex(TypeError, "SetThetaResolution argument 1: integer argument expected, got float"):
            sphere.SetThetaResolution(20.0)

    def testThroughAProperty(self):
        sphere = vtkSphereSource()
        with self.assertRaisesRegex(TypeError, r"argument 1: .*\bstr\b"):
            sphere.radius = "big"


if __name__ == "__main__":
    Testing.main([(TestArgumentErrorMessage, "test")])
