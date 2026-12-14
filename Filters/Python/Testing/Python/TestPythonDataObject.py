"""vtkPythonDataObject: a data type defined in Python, moved through a pipeline."""

import copy
import gc
import io
import sys
import weakref

from vtkmodules.vtkCommonCore import (VTK_DOUBLE, VTK_EXTERNAL_DATA_OBJECT,
                                       VTK_POLY_DATA, VTK_STRING, vtkCommand, vtkDoubleArray,
                                       vtkIntArray, vtkObject, vtkPoints)
from vtkmodules.vtkCommonDataModel import vtkDataObject, vtkDataObjectSummary, vtkPolyData
from vtkmodules.vtkCommonExecutionModel import vtkAlgorithm
from vtkmodules.vtkFiltersCore import vtkExternalDataToDataObject, vtkPassThrough
from vtkmodules.vtkFiltersPython import vtkPythonDataObject
from vtkmodules.util.vtkAlgorithm import VTKPythonAlgorithmBase
from vtkmodules.util.misc import calldata_type
from vtkmodules.test import Testing


class Payload:
    """What a Python data object holds: here a list, so copies can be told apart."""

    def __init__(self, values):
        self.values = list(values)


class MyData(vtkPythonDataObject):
    memory_size_mock_value = 1000

    def __init__(self, payload=None):
        self.payload = payload
        self.made_by_init = True

    def OnShallowCopy(self, source):
        self.payload = getattr(source, "payload", None)

    def OnDeepCopy(self, source):
        self.payload = copy.deepcopy(getattr(source, "payload", None))

    def OnInitialize(self):
        self.payload = None

    def OnGetActualMemorySize(self):
        return 0 if self.payload is None else MyData.memory_size_mock_value

    def OnPrintSelf(self, indent):
        values = None if self.payload is None else self.payload.values
        return f"{indent}Payload: {values}\n"


class MoreData(MyData):
    pass


class OtherData(vtkPythonDataObject):
    def OnShallowCopy(self, source):
        self.payload = getattr(source, "payload", None)


# The same name as MyData, in another module.
Twin = type("MyData", (vtkPythonDataObject,),
            {"__module__": "elsewhere", "OnShallowCopy": OtherData.OnShallowCopy})


class Described(MyData):
    """MyData whose values are the x of points (x, 0, 0), as vtkExternalDataObject
    asks: described, its range computed, converted to a vtkPolyData."""

    def OnDescribe(self, summary):
        if self.payload is None:
            return False
        values = self.payload.values
        summary.SetKind("test.values")
        summary.SetBounds(min(values), max(values), 0, 0, 0, 0)
        summary.SetNumberOfElements(vtkDataObject.FIELD_ASSOCIATION_POINTS, len(values))
        summary.AddArray("x", vtkDataObject.FIELD_ASSOCIATION_POINTS, 1, VTK_DOUBLE)
        return True

    def OnComputeRange(self, name, association, component):
        if self.payload is None or name != "x":
            return None
        return min(self.payload.values), max(self.payload.values)

    def OnGetConvertedDataObjectType(self):
        return VTK_POLY_DATA

    def OnConvertTo(self, output):
        points, x = vtkPoints(), vtkDoubleArray(name="x")
        for value in self.payload.values:
            points.InsertNextPoint(value, 0, 0)
            x.InsertNextValue(value)
        output.points = points
        output.point_data.AddArray(x)
        return True


class Source(VTKPythonAlgorithmBase):
    """Gives a MyData (or ``kind``, made by ``make``) holding ``values``; raises if
    ``fail``."""

    def __init__(self, kind=MyData, make=None):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=0, nOutputPorts=1,
                                        outputType=kind.__name__)
        self.kind = kind
        self.make = make
        self.values = [1, 2, 3]
        self.fail = False

    def RequestDataObject(self, request, inInfo, outInfo):
        info = outInfo.GetInformationObject(0)
        if type(info.Get(vtkDataObject.DATA_OBJECT())) is not self.kind:
            info.Set(vtkDataObject.DATA_OBJECT(), (self.make or self.kind)())
        return 1

    def RequestData(self, request, inInfo, outInfo):
        if self.fail:
            raise RuntimeError("asked to fail")
        self.GetOutputData(outInfo, 0).payload = Payload(self.values)
        return 1


class Sink(VTKPythonAlgorithmBase):
    """Takes ``inputType``; keeps what it was given."""

    def __init__(self, inputType="MyData"):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=1, inputType=inputType,
                                        nOutputPorts=0)
        self.received = None

    def RequestData(self, request, inInfo, outInfo):
        self.received = self.GetInputData(inInfo, 0, 0)
        return 1


class TestPythonDataObject(Testing.vtkTest):
    def testType(self):
        data = MoreData()
        self.assertEqual(data.GetDataObjectType(), VTK_EXTERNAL_DATA_OBJECT)
        self.assertEqual(data.GetClassName(), "vtkPythonDataObject")
        self.assertEqual(data.GetPythonClassName(), "MoreData")
        here = MoreData.__module__
        self.assertEqual(data.GetDataTypeName(), here + ".MoreData")
        # The Python classes are data types, by name or by module and qualified name.
        for name in ("MoreData", "MyData", here + ".MoreData", here + ".MyData",
                     "vtkPythonDataObject", "vtkExternalDataObject", "vtkDataObject", "vtkObject"):
            self.assertTrue(data.IsDataType(name), name)
        for name in ("OtherData", here + ".OtherData", "vtkDataSet", "elsewhere.MyData"):
            self.assertFalse(data.IsDataType(name), name)
        self.assertFalse(MyData().IsDataType("MoreData"))
        # IsA() knows the C++ classes only.
        self.assertTrue(data.IsA("vtkPythonDataObject"))
        self.assertTrue(data.IsA("vtkDataObject"))
        self.assertFalse(data.IsA("MoreData"))
        self.assertFalse(data.IsA("MyData"))
        # VTK's own data objects answer as IsA() does.
        self.assertTrue(vtkPolyData().IsDataType("vtkDataSet"))
        self.assertEqual(vtkPolyData().GetDataTypeName(), "vtkPolyData")

    def testNewInstance(self):
        data = MoreData(Payload([1]))
        made = data.NewInstance()
        self.assertIs(type(made), MoreData)
        self.assertTrue(made.made_by_init)
        self.assertIsNone(made.payload)
        self.assertIsNot(made, data)

    def testCopies(self):
        data = MyData(Payload([1, 2]))
        data.GetFieldData().AddArray(vtkIntArray(name="kept"))
        shallow, deep = MyData(), MyData()
        shallow.ShallowCopy(data)
        deep.DeepCopy(data)
        self.assertIs(shallow.payload, data.payload)
        self.assertIsNot(deep.payload, data.payload)
        self.assertEqual(deep.payload.values, [1, 2])
        # vtkDataObject's part is done too.
        self.assertIsNotNone(shallow.GetFieldData().GetArray("kept"))
        self.assertIsNotNone(deep.GetFieldData().GetArray("kept"))
        data.Initialize()
        self.assertIsNone(data.payload)

    def testMemorySize(self):
        empty, full = MyData(), MyData(Payload([1]))
        self.assertEqual(full.GetActualMemorySize() - empty.GetActualMemorySize(),
                         MyData.memory_size_mock_value)

    def testPrint(self):
        # str() writes what OnPrintSelf gives, at Print()'s indentation, for an object
        # made in Python and for a pipeline's output.
        data = MyData(Payload([1, 2]))
        self.assertIn("\n  Payload: [1, 2]\n", str(data))
        self.assertTrue(str(data).startswith("MyData ("), str(data))
        self.assertIn("PythonClassName: MyData", str(data))
        self.assertNotIn("Payload", str(OtherData()))
        source = Source()
        source.Update()
        out = source.GetOutputDataObject(0)
        self.assertIn("Payload:", str(out))
        # A hook that raises reports the error, naming the Python class, and prints
        # the rest.
        class Broken(MyData):
            def OnPrintSelf(self, indent):
                raise RuntimeError("no")
        broken = Broken()
        errors = []

        @calldata_type(VTK_STRING)
        def report(caller, event, message):
            errors.append(message)

        # With an observer, the error goes to it alone.
        broken.AddObserver(vtkCommand.ErrorEvent, report)
        self.assertIn("PythonClassName: Broken", str(broken))
        self.assertEqual(len(errors), 1)
        self.assertIn("Broken (", errors[0])
        self.assertIn("OnPrintSelf", errors[0])

    def testCppMade(self):
        # One made in C++ (here its plain wrapper) has no hooks and is a vtkDataObject.
        data = vtkPythonDataObject()
        self.assertEqual(data.GetPythonClassName(), "vtkPythonDataObject")
        self.assertEqual(data.GetDataTypeName(), "vtkPythonDataObject")
        self.assertTrue(data.IsDataType("vtkDataObject"))
        self.assertFalse(data.IsDataType("MyData"))
        data.ShallowCopy(MyData(Payload([1])))
        self.assertIs(type(data.NewInstance()), vtkPythonDataObject)

    def testThroughCpp(self):
        # vtkPassThrough does what ParaView's post filter does: it keeps its output if
        # it is of its input's type, else makes one with NewInstance(); then ShallowCopy(). Nothing holds the outputs in Python between.
        source, sink = Source(), Sink()
        passing = vtkPassThrough()
        passing.SetInputConnection(source.GetOutputPort())
        sink.SetInputConnection(passing.GetOutputPort())
        sink.Update()
        received = sink.received
        self.assertIs(type(received), MyData)
        self.assertEqual(received.payload.values, [1, 2, 3])
        self.assertIsNot(received, source.GetOutputDataObject(0))
        self.assertIs(received.payload, source.GetOutputDataObject(0).payload)
        del received
        sink.received = None
        gc.collect()
        # The output's Python class and attributes survive with no Python reference.
        again = passing.GetOutputDataObject(0)
        self.assertIs(type(again), MyData)
        self.assertEqual(again.payload.values, [1, 2, 3])
        # Executing again replaces the payload.
        source.values = [4]
        source.Modified()
        sink.Update()
        self.assertEqual(sink.received.payload.values, [4])

    def testCppNames(self):
        # A Python class named like a C++ class is not that class: not to IsA() and
        # SafeDownCast(), and not to a filter that requires the C++ class.
        Impostor = type("vtkPolyData", (vtkPythonDataObject,), {})
        data = Impostor()
        self.assertFalse(data.IsA("vtkPolyData"))
        self.assertIsNone(vtkPolyData.SafeDownCast(data))
        self.assertFalse(data.IsDataType("vtkPolyData"))
        self.assertTrue(data.IsDataType(Impostor.__module__ + ".vtkPolyData"))
        vtkObject.GlobalWarningDisplayOff()
        try:
            sink = Sink("vtkPolyData")
            sink.SetInputDataObject(data)
            sink.Update()
            self.assertIsNone(sink.received)
        finally:
            vtkObject.GlobalWarningDisplayOn()

    def testSameNameOtherModule(self):
        # Two classes of one name: the module and qualified name tell them apart.
        here = MyData.__module__ + ".MyData"
        self.assertEqual(Twin().GetDataTypeName(), "elsewhere.MyData")
        self.assertTrue(Twin().IsDataType("MyData"))
        self.assertFalse(Twin().IsDataType(here))
        self.assertTrue(MyData().IsDataType(here))
        vtkObject.GlobalWarningDisplayOff()
        try:
            for kind, accepted in ((MyData, True), (Twin, False)):
                source, sink = Source(kind), Sink(here)
                sink.SetInputConnection(source.GetOutputPort())
                sink.Update()
                self.assertEqual(sink.received is not None, accepted, kind.__module__)
        finally:
            vtkObject.GlobalWarningDisplayOn()

    def testThroughCppNewType(self):
        # A pass-through makes a new output when its input's Python class changes: to
        # an unrelated class, to one of the same name, back, and to a subclass. As for
        # C++ classes, an output of a subclass is kept for an input of its base.
        source, sink = Source(vtkPythonDataObject), Sink("vtkPythonDataObject")
        passing = vtkPassThrough()
        passing.SetInputConnection(source.GetOutputPort())
        sink.SetInputConnection(passing.GetOutputPort())
        for kind, kept in ((MyData, MyData), (OtherData, OtherData), (Twin, Twin),
                           (MyData, MyData), (MoreData, MoreData), (MyData, MoreData)):
            source.kind = kind
            source.values = [kind.__name__]
            source.Modified()
            sink.Update()
            self.assertIs(type(sink.received), kept)
            self.assertEqual(sink.received.payload.values, [kind.__name__])

    def testNewInstanceFails(self):
        # A class that cannot be made with no arguments: the pass-through's copy is a
        # plain vtkPythonDataObject, the error is reported, and a filter that requires
        # the class refuses the copy.
        class Needy(MyData):
            def __init__(self, required):
                MyData.__init__(self)

        source = Source(Needy, make=lambda: Needy(1))
        source.Update()
        errors = []

        @calldata_type(VTK_STRING)
        def report(caller, event, message):
            errors.append(message)

        refused = []

        @calldata_type(VTK_STRING)
        def refuse(caller, event, message):
            refused.append(message)

        source.GetOutputDataObject(0).AddObserver(vtkCommand.ErrorEvent, report)
        passing = vtkPassThrough()
        passing.SetInputConnection(source.GetOutputPort())
        sink = Sink("Needy")
        sink.SetInputConnection(passing.GetOutputPort())
        sink.GetExecutive().AddObserver(vtkCommand.ErrorEvent, refuse)
        sink.Update()
        self.assertEqual(len(errors), 1)
        self.assertIn("Needy (", errors[0])
        self.assertIn("NewInstance", errors[0])
        self.assertTrue(refused)
        self.assertIs(type(passing.GetOutputDataObject(0)), vtkPythonDataObject)
        self.assertIsNone(sink.received)

    def testDeepCopyThrough(self):
        source, sink = Source(), Sink()
        passing = vtkPassThrough(deep_copy_input=True)
        passing.SetInputConnection(source.GetOutputPort())
        sink.SetInputConnection(passing.GetOutputPort())
        sink.Update()
        self.assertEqual(sink.received.payload.values, [1, 2, 3])
        self.assertIsNot(sink.received.payload, source.GetOutputDataObject(0).payload)

    def testInputChecks(self):
        # The refusals below are reported as VTK errors, which are expected here.
        vtkObject.GlobalWarningDisplayOff()
        try:
            # A filter that names a Python class takes it and its subclasses only.
            for kind, accepted in ((MyData, True), (MoreData, True), (OtherData, False)):
                source, sink = Source(kind), Sink("MyData")
                sink.SetInputConnection(source.GetOutputPort())
                sink.Update()
                self.assertEqual(sink.received is not None, accepted, kind.__name__)
            # VTK's own types are refused, and a filter asking for vtkDataSet refuses ours.
            sink = Sink("MyData")
            sink.SetInputDataObject(vtkPolyData())
            sink.Update()
            self.assertIsNone(sink.received)
            # The source held: a port does not keep its producer alive.
            source, sink = Source(), Sink("vtkDataSet")
            sink.SetInputConnection(source.GetOutputPort())
            sink.Update()
            self.assertIsNone(sink.received)
        finally:
            vtkObject.GlobalWarningDisplayOn()

    def testExternalDataHooks(self):
        data = Described(Payload([2.0, -1.0, 5.0]))
        summary = vtkDataObjectSummary()
        self.assertTrue(data.Describe(summary))
        self.assertEqual(summary.GetKind(), "test.values")
        bounds = [0.0] * 6
        summary.GetBounds(bounds)
        self.assertEqual(bounds[:2], [-1.0, 5.0])
        self.assertEqual(summary.GetNumberOfElements(vtkDataObject.FIELD_ASSOCIATION_POINTS), 3)
        self.assertEqual(summary.FindArray("x", vtkDataObject.FIELD_ASSOCIATION_POINTS), 0)
        values = [0.0, 0.0]
        self.assertTrue(data.ComputeRange("x", vtkDataObject.FIELD_ASSOCIATION_POINTS, 0, values))
        self.assertEqual(values, [-1.0, 5.0])
        # None: no such array.
        self.assertFalse(data.ComputeRange("y", vtkDataObject.FIELD_ASSOCIATION_POINTS, 0, values))
        self.assertEqual(data.GetConvertedDataObjectType(), VTK_POLY_DATA)
        # A class without the hooks: nothing to describe, no range, no conversion.
        plain = MyData(Payload([1]))
        self.assertFalse(plain.Describe(vtkDataObjectSummary()))
        self.assertFalse(plain.ComputeRange("x", 0, 0, values))
        self.assertEqual(plain.GetConvertedDataObjectType(), -1)
        self.assertFalse(plain.ConvertTo(vtkPolyData()))

    def testConvertedThroughCpp(self):
        # Through a C++ pass-through, then converted by vtkExternalDataToDataObject,
        # which makes its output from OnGetConvertedDataObjectType before the data.
        source = Source(Described)
        source.values = [3.0, 1.0, 2.0]
        passing = vtkPassThrough()
        passing.SetInputConnection(source.GetOutputPort())
        convert = vtkExternalDataToDataObject()
        convert.SetInputConnection(passing.GetOutputPort())
        convert.Update()
        output = convert.GetOutputDataObject(0)
        self.assertIsInstance(output, vtkPolyData)
        self.assertEqual(output.GetNumberOfPoints(), 3)
        x = output.GetPointData().GetArray("x")
        self.assertEqual([x.GetValue(i) for i in range(3)], [3.0, 1.0, 2.0])

    def testHookRaises(self):
        class Broken(Described):
            def OnComputeRange(self, name, association, component):
                raise ValueError("no range here")

            def OnDescribe(self, summary):
                return "not a summary"[100]

        data = Broken(Payload([1.0]))
        errors = []

        @calldata_type(VTK_STRING)
        def report(caller, event, message):
            errors.append(message)

        data.AddObserver(vtkCommand.ErrorEvent, report)
        values = [0.0, 0.0]
        self.assertFalse(data.ComputeRange("x", 0, 0, values))
        self.assertFalse(data.Describe(vtkDataObjectSummary()))
        self.assertEqual(len(errors), 2)
        self.assertIn("OnComputeRange", errors[0])
        self.assertIn("OnDescribe", errors[1])

    def testHookErrorKeepsNoFrames(self):
        # A hook that raises is printed without keeping its traceback in sys.last_exc,
        # whose frames would keep what the hook referenced alive.
        made = []

        class Broken(Described):
            def OnComputeRange(self, name, association, component):
                temporary = Payload([2.0])
                made.append(weakref.ref(temporary))
                raise ValueError("no range here")

        data = Broken(Payload([1.0]))
        data.AddObserver(vtkCommand.ErrorEvent, lambda caller, event: None)
        stderr, sys.stderr = sys.stderr, io.StringIO()
        try:
            self.assertFalse(data.ComputeRange("x", 0, 0, [0.0, 0.0]))
            printed = sys.stderr.getvalue()
        finally:
            sys.stderr = stderr
        self.assertIn("no range here", printed)
        gc.collect()
        self.assertIsNone(made[0](), "the traceback kept it")

    def testFailedRunLeavesNothing(self):
        source = Source()
        source.Update()
        self.assertEqual(source.GetOutputDataObject(0).payload.values, [1, 2, 3])
        source.fail = True
        source.Modified()
        # The exception is printed as the algorithm's error, which is expected here.
        vtkObject.GlobalWarningDisplayOff()
        try:
            source.Update()
        finally:
            vtkObject.GlobalWarningDisplayOn()
        # The executive initialized the output before RequestData.
        self.assertIsNone(source.GetOutputDataObject(0).payload)


if __name__ == "__main__":
    Testing.main([(TestPythonDataObject, "test")])
