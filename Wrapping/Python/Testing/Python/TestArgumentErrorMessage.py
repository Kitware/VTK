#!/usr/bin/env python
"""A wrong argument names the method, the argument, and what was wrong with
it, as Python reported it."""

from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.test import Testing


class TestArgumentErrorMessage(Testing.vtkTest):
    def testReasonIsKept(self):
        sphere = vtkSphereSource()
        with self.assertRaises(TypeError) as raised:
            sphere.SetThetaResolution(20.0)
        message = str(raised.exception)
        self.assertIn("SetThetaResolution argument 1: ", message)
        self.assertIn("float", message)  # "integer argument expected, got float"

    def testThroughAProperty(self):
        sphere = vtkSphereSource()
        with self.assertRaises(TypeError) as raised:
            sphere.radius = "big"
        message = str(raised.exception)
        self.assertTrue(message.split(": ", 1)[-1].strip(), f"no reason in {message!r}")


if __name__ == "__main__":
    Testing.main([(TestArgumentErrorMessage, "test")])
