"""A Python algorithm's exception is printed even when observers run as VTK reports it.

When a Python algorithm's method raises, vtkPythonAlgorithm reports the failure with
vtkErrorMacro, which invokes ErrorEvent observers and the output window, and then prints
the exception. A Python observer run there must not lose the exception: an observer
without a CallDataType used to clear it, and Python code that collected garbage with a
weak reference's callback pending had the callback take it. Printed, the exception is
not kept in sys.last_exc, whose traceback held the failed method's frames, and every
object they referenced, until another error replaced it.
"""

import gc
import io
import sys
import weakref

import numpy

from vtkmodules.vtkCommonCore import vtkCommand, vtkObject
from vtkmodules.util.vtkAlgorithm import VTKPythonAlgorithmBase
from vtkmodules.test import Testing


class Failing(VTKPythonAlgorithmBase):
    def __init__(self):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=0, nOutputPorts=1,
                                        outputType="vtkImageData")

    def RequestData(self, request, inInfo, outInfo):
        raise FileNotFoundError("no file named missing")


class Node:
    pass


class Temporary:
    def __init__(self):
        self.values = numpy.zeros(1000)


class FailingWithTemporary(Failing):
    made = []

    def RequestData(self, request, inInfo, outInfo):
        temporary = Temporary()
        FailingWithTemporary.made.append(weakref.ref(temporary))
        raise MemoryError("out of memory")


def ignoring(caller, event):
    pass


def collecting(caller, event):
    a, b = Node(), Node()
    a.b, b.a = b, a
    keep = weakref.ref(a, lambda ref: None)
    del a, b
    gc.collect()


class TestPythonAlgorithmObservedFailure(Testing.vtkTest):
    def setUp(self):
        # The failures are expected: do not log them, or the test fails on their output.
        self.warnings = vtkObject.GetGlobalWarningDisplay()
        vtkObject.GlobalWarningDisplayOff()

    def tearDown(self):
        vtkObject.SetGlobalWarningDisplay(self.warnings)

    def printed(self, observer):
        algorithm = Failing()
        if observer is not None:
            algorithm.AddObserver(vtkCommand.ErrorEvent, observer)
        stderr, sys.stderr = sys.stderr, io.StringIO()
        try:
            algorithm.Update()
            return sys.stderr.getvalue()
        finally:
            sys.stderr = stderr

    def testUnobserved(self):
        self.assertIn("no file named missing", self.printed(None))

    def testObserverWithoutCallData(self):
        self.assertIn("no file named missing", self.printed(ignoring))

    def testObserverThatCollects(self):
        self.assertIn("no file named missing", self.printed(collecting))

    def testTheFailedMethodsObjectsAreFreed(self):
        algorithm = FailingWithTemporary()
        stderr, sys.stderr = sys.stderr, io.StringIO()
        try:
            algorithm.Update()
        finally:
            sys.stderr = stderr
        gc.collect()
        self.assertIsNone(FailingWithTemporary.made[0](), "the traceback kept it")


if __name__ == "__main__":
    Testing.main([(TestPythonAlgorithmObservedFailure, "test")])
