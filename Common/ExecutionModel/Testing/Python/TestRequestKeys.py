"""Request and meta-data keys made from Python.

A request key copies itself upstream in REQUEST_UPDATE_EXTENT and runs its
producer again only when the request changes (it stores the request it was
produced for in the data object's information). A meta-data key copies itself
downstream in REQUEST_INFORMATION.
"""
from vtkmodules.util import keys
from vtkmodules.vtkCommonCore import vtkInformation
from vtkmodules.util.vtkAlgorithm import VTKPythonAlgorithmBase
from vtkmodules.vtkCommonDataModel import vtkPolyData
from vtkmodules.test import Testing

NUMBER = keys.MakeKey(keys.IntegerRequestKey, "NUMBER", "TestRequestKeys")
NAMES = keys.MakeKey(keys.StringVectorRequestKey, "NAMES", "TestRequestKeys")
LABELS = keys.MakeKey(keys.StringVectorMetaDataKey, "LABELS", "TestRequestKeys")
COUNTS = keys.MakeKey(keys.IntegerVectorMetaDataKey, "COUNTS", "TestRequestKeys")
BOXES = keys.MakeKey(keys.DoubleVectorMetaDataKey, "BOXES", "TestRequestKeys")


def names(info):
    if not info.Has(NAMES):
        return None
    return [NAMES.Get(info, i) for i in range(NAMES.Length(info))]


class Source(VTKPythonAlgorithmBase):
    """Tells meta-data; records the requests it executed for."""

    def __init__(self):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=0, nOutputPorts=1,
                                        outputType="vtkPolyData")
        self.executed = []

    def RequestInformation(self, request, inInfo, outInfo):
        info = outInfo.GetInformationObject(0)
        LABELS.Append(info, "a")
        LABELS.Append(info, "b")
        info.Set(COUNTS, (3, 4), 2)
        info.Set(BOXES, (0.0, 1.0, 0.0, 1.0, 0.0, 1.0), 6)
        return 1

    def RequestData(self, request, inInfo, outInfo):
        info = outInfo.GetInformationObject(0)
        self.executed.append((info.Get(NUMBER) if info.Has(NUMBER) else None, names(info)))
        return 1


class PassThrough(VTKPythonAlgorithmBase):
    """Knows no key; counts its executions."""

    def __init__(self):
        VTKPythonAlgorithmBase.__init__(self, nInputPorts=1, inputType="vtkPolyData",
                                        nOutputPorts=1, outputType="vtkPolyData")
        self.executions = 0

    def RequestData(self, request, inInfo, outInfo):
        self.executions += 1
        vtkPolyData.GetData(outInfo).ShallowCopy(vtkPolyData.GetData(inInfo[0]))
        return 1


class AddsAName(PassThrough):
    """Adds a name of its own to the request, after the pipeline copied it."""

    def RequestUpdateExtent(self, request, inInfo, outInfo):
        upstream = inInfo[0].GetInformationObject(0)
        asked = names(outInfo.GetInformationObject(0)) or []
        upstream.Remove(NAMES)
        for name in sorted({*asked, "own"}):
            NAMES.Append(upstream, name)
        return 1


def update(algorithm, number=None, requested=None):
    algorithm.UpdateInformation()
    info = algorithm.GetOutputInformation(0)
    if number is not None:
        info.Set(NUMBER, number)
    if requested is not None:
        info.Remove(NAMES)
        for name in requested:
            NAMES.Append(info, name)
    algorithm.Update()


class TestRequestKeys(Testing.vtkTest):
    def test_a_string_vector_copies_whole(self):
        longer, shorter, none = vtkInformation(), vtkInformation(), vtkInformation()
        for name in ("x", "y"):
            NAMES.Append(longer, name)
        NAMES.Append(shorter, "x")
        NAMES.ShallowCopy(shorter, longer)
        self.assertEqual(names(longer), ["x"])
        NAMES.ShallowCopy(none, longer)
        self.assertFalse(longer.Has(NAMES))

    def test_an_integer_request_runs_again_only_when_it_changes(self):
        source = Source()
        middle = PassThrough()
        middle.SetInputConnection(source.GetOutputPort())
        update(middle, number=3)
        update(middle, number=3)
        self.assertEqual(source.executed, [(3, None)])
        self.assertEqual(middle.executions, 1)
        update(middle, number=4)
        self.assertEqual(source.executed, [(3, None), (4, None)])
        self.assertEqual(middle.executions, 2)

    def test_a_string_vector_request_runs_again_only_when_it_changes(self):
        source = Source()
        middle = PassThrough()
        middle.SetInputConnection(source.GetOutputPort())
        update(middle, requested=["x", "y"])
        update(middle, requested=["x", "y"])
        update(middle)                                  # the request stays
        self.assertEqual(source.executed, [(None, ["x", "y"])])
        update(middle, requested=["x"])
        self.assertEqual(source.executed[-1], (None, ["x"]))
        self.assertEqual(middle.executions, 2)

    def test_a_filter_adds_to_a_request(self):
        source = Source()
        adds = AddsAName()
        adds.SetInputConnection(source.GetOutputPort())
        update(adds, requested=["x"])
        self.assertEqual(source.executed, [(None, ["own", "x"])])
        update(adds, requested=["x"])
        self.assertEqual(len(source.executed), 1)

    def test_meta_data_flows_downstream(self):
        source = Source()
        middle = PassThrough()
        middle.SetInputConnection(source.GetOutputPort())
        middle.UpdateInformation()
        info = middle.GetOutputInformation(0)
        self.assertEqual([LABELS.Get(info, i) for i in range(LABELS.Length(info))], ["a", "b"])
        self.assertEqual(list(info.Get(COUNTS)), [3, 4])
        self.assertEqual(list(info.Get(BOXES)), [0.0, 1.0, 0.0, 1.0, 0.0, 1.0])
        self.assertEqual(source.executed, [])          # nothing executed to tell it


if __name__ == "__main__":
    Testing.main([(TestRequestKeys, "test")])
