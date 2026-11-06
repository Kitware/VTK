"""vtkOverlappingAMR.SetAMRBoxes and GetAMRBoxes: every block's box at once,
against SetAMRBox and GetAMRBox one block at a time."""

import numpy

from vtkmodules.vtkCommonCore import (
    vtkDoubleArray,
    vtkIntArray,
    vtkObject,
    vtkTypeInt64Array,
)
from vtkmodules.vtkCommonDataModel import vtkAMRBox, vtkOverlappingAMR
from vtkmodules.test import Testing

# Two levels, ratio 2: level 0 two boxes side by side, level 1 three, the last of
# them unset (an invalid box).
BOXES = numpy.array(
    [
        [0, 0, 0, 3, 7, 3],
        [4, 0, 0, 7, 7, 3],
        [2, 2, 2, 5, 5, 5],
        [6, 2, 2, 9, 5, 5],
        [0, 0, 0, -2, -2, -2],
    ],
    dtype=numpy.int32,
)


def hierarchy(blocks=(2, 3)):
    amr = vtkOverlappingAMR()
    amr.Initialize(list(blocks))
    amr.SetOrigin([1.0, 2.0, 3.0])
    amr.SetSpacing(0, [1.0, 1.0, 1.0])
    amr.SetSpacing(1, [0.5, 0.5, 0.5])
    amr.SetRefinementRatio(0, 2)
    return amr


def boxes_of(amr):
    """Every block's box by GetAMRBox, as (lo, hi); an invalid one as
    vtkAMRBox::Invalidate leaves it."""
    out = []
    for level in range(amr.GetNumberOfLevels()):
        for i in range(amr.GetNumberOfBlocks(level)):
            box = amr.GetAMRBox(level, i)
            if box.IsInvalid():
                out.append([0, 0, 0, -2, -2, -2])
                continue
            lo, hi = [0, 0, 0], [0, 0, 0]
            box.GetDimensions(lo, hi)
            out.append(lo + hi)
    return numpy.array(out)


def quietly(call):
    """``call()`` with VTK's error output off (an expected refusal)."""
    shown = vtkObject.GetGlobalWarningDisplay()
    vtkObject.GlobalWarningDisplayOff()
    try:
        return call()
    finally:
        vtkObject.SetGlobalWarningDisplay(shown)


def one_by_one(boxes, blocks=(2, 3)):
    amr = hierarchy(blocks)
    index = 0
    for level in range(amr.GetNumberOfLevels()):
        for i in range(amr.GetNumberOfBlocks(level)):
            lo, hi = boxes[index, :3], boxes[index, 3:]
            if (hi < lo - 1).any():
                index += 1
                continue                    # left unset, as Initialize leaves it
            amr.SetAMRBox(level, i, vtkAMRBox([int(v) for v in lo], [int(v) for v in hi]))
            index += 1
    return amr


class TestOverlappingAMRBoxes(Testing.vtkTest):
    def testSetAsSetAMRBox(self):
        expected = one_by_one(BOXES)
        amr = hierarchy()
        self.assertTrue(amr.SetAMRBoxes(vtkIntArray(BOXES)))
        numpy.testing.assert_array_equal(boxes_of(amr), boxes_of(expected))
        self.assertTrue(amr.GetAMRBox(1, 2).IsInvalid())
        for level, i in [(0, 0), (0, 1), (1, 0), (1, 1)]:
            got, want = [0.0] * 6, [0.0] * 6
            amr.GetBounds(level, i, got)
            expected.GetBounds(level, i, want)
            self.assertEqual(got, want)

    def testBoundsAsSetAMRBox(self):
        # The hierarchy's bounds, which CheckValidity holds the origin to (with
        # every box set), are updated as SetAMRBox updates them; left unset, the
        # check fails.
        valid = BOXES[:4]
        self.assertFalse(quietly(hierarchy((2, 2)).CheckValidity))
        self.assertTrue(one_by_one(valid, (2, 2)).CheckValidity())
        amr = hierarchy((2, 2))
        self.assertTrue(amr.SetAMRBoxes(vtkIntArray(valid)))
        self.assertTrue(amr.CheckValidity())

    def testGetRoundTrips(self):
        amr = hierarchy()
        amr.SetAMRBoxes(vtkIntArray(BOXES))
        out = vtkIntArray()
        amr.GetAMRBoxes(out)
        self.assertEqual(out.GetNumberOfComponents(), 6)
        numpy.testing.assert_array_equal(numpy.asarray(out), BOXES)
        again = hierarchy()
        self.assertTrue(again.SetAMRBoxes(out))
        numpy.testing.assert_array_equal(boxes_of(again), BOXES)

    def testPlanesAndAnyIntegerType(self):
        # A 2D hierarchy: the k axis empty (hi = lo - 1), as VTK writes a 2D box.
        planes = BOXES.astype(numpy.int64)
        planes[:4, 2], planes[:4, 5] = 0, -1
        amr = hierarchy()
        self.assertTrue(amr.SetAMRBoxes(vtkTypeInt64Array(planes)))
        numpy.testing.assert_array_equal(boxes_of(amr), planes)
        self.assertTrue(amr.GetAMRBox(0, 0).EmptyDimension(2))
        self.assertFalse(amr.GetAMRBox(0, 0).IsInvalid())

    def testNoCopies(self):
        # NumPy's memory goes in as it is, and GetAMRBoxes' comes out as it is.
        given = vtkIntArray(BOXES)
        self.assertEqual(numpy.asarray(given).ctypes.data, BOXES.ctypes.data)
        amr = hierarchy()
        amr.SetAMRBoxes(given)
        out = vtkIntArray()
        amr.GetAMRBoxes(out)
        view = numpy.asarray(out)
        self.assertEqual(view.shape, (5, 6))
        self.assertEqual(view.reshape(-1, 2, 3)[3, 1].tolist(), [9, 5, 5])

    def testRefused(self):
        amr = hierarchy()
        amr.SetAMRBoxes(vtkIntArray(BOXES))
        too_big = BOXES.astype(numpy.int64)
        too_big[1, 3] = 2**31 + 4  # would wrap to a negative int
        refused = [
            vtkIntArray(BOXES[:4]),                     # a tuple short
            vtkIntArray(BOXES[:, :3]),                  # 3 components
            vtkDoubleArray(BOXES.astype(numpy.float64)),  # not integers
            vtkTypeInt64Array(too_big),                 # a value past INT_MAX
            vtkTypeInt64Array(-too_big),                # a value below INT_MIN
            None,
        ]
        for boxes in refused:
            self.assertFalse(quietly(lambda: amr.SetAMRBoxes(boxes)))
        numpy.testing.assert_array_equal(boxes_of(amr), BOXES)

    def testWithoutMetaData(self):
        amr = vtkOverlappingAMR()
        self.assertFalse(quietly(lambda: amr.SetAMRBoxes(vtkIntArray(BOXES))))
        out = vtkIntArray(BOXES)  # holds something before
        amr.GetAMRBoxes(out)
        self.assertEqual(out.GetNumberOfTuples(), 0)
        self.assertEqual(out.GetNumberOfComponents(), 6)


if __name__ == "__main__":
    Testing.main([(TestOverlappingAMRBoxes, "test")])
