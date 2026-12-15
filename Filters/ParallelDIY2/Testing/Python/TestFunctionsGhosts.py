# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""The reductions in vtkmodules.util.functions, and the numpy statistics on
partitioned arrays, count every point and cell once: they skip ghost cells
and the points that the pieces of a mesh share. On one process; see
Parallel/MPI/Testing/Python/TestParallelFunctions.py for many."""

try:
    import numpy as np
except ImportError:
    import vtkmodules.test.Testing
    print("This test requires numpy!")
    vtkmodules.test.Testing.skip()

from vtkmodules.vtkCommonDataModel import vtkPartitionedDataSet, vtkStructuredGrid
from vtkmodules.vtkFiltersCore import vtkContourFilter
from vtkmodules.vtkFiltersGeneral import vtkImageDataToPointSet
from vtkmodules.vtkImagingCore import vtkRTAnalyticSource
from vtkmodules.util import functions
from vtkmodules.test import Testing


def piece(i, n):
    wavelet = vtkRTAnalyticSource()
    wavelet.UpdatePiece(i, n, 0)
    return wavelet.GetOutput()


def structured_piece(i, n):
    grid = vtkStructuredGrid()
    grid.ShallowCopy((piece(i, n) >> vtkImageDataToPointSet())())
    return grid


def partitioned(parts):
    pds = vtkPartitionedDataSet()
    for i, part in enumerate(parts):
        pds.SetPartition(i, part)
    return pds


class TestFunctionsGhosts(Testing.vtkTest):

    def setUp(self):
        self.whole = np.asarray(piece(0, 1).point_data["RTData"])
        self.parts = [piece(i, 4) for i in range(4)]
        self.rtdata = partitioned(self.parts).point_data["RTData"]

    def testSharedPointsCountOnce(self):
        # The 4 pieces have 10164 points, 9261 of them distinct.
        a = self.rtdata
        self.assertEqual(int(functions.array_count(a, None, None)), 9261)
        self.assertAlmostEqual(float(functions.sum(a)),
                               float(np.sum(self.whole, dtype=np.float64)), delta=1)
        self.assertAlmostEqual(float(functions.mean(a)), float(np.mean(self.whole)), places=4)
        self.assertAlmostEqual(float(functions.std(a)), float(np.std(self.whole)), places=3)
        self.assertEqual(float(functions.min(a)), float(np.min(self.whole)))
        self.assertEqual(float(functions.max(a)), float(np.max(self.whole)))

    def testNumpyStatistics(self):
        a = self.rtdata
        self.assertEqual(float(np.median(a)), float(np.median(self.whole)))
        self.assertEqual(float(np.percentile(a, 90)), float(np.percentile(self.whole, 90)))
        counts, _ = np.histogram(a, bins=5, range=(0, 300))
        expected, _ = np.histogram(self.whole, bins=5, range=(0, 300))
        self.assertTrue(np.array_equal(counts, expected))

    def testPerBlockUnchanged(self):
        # A per-block value describes the whole block, shared points included.
        sums = functions.sum_per_block(self.rtdata)
        for block, part in zip(sums.arrays, self.parts):
            self.assertAlmostEqual(float(block),
                                   float(np.sum(part.point_data["RTData"], dtype=np.float64)),
                                   delta=1)

    def testOneDatasetUnchanged(self):
        a = piece(0, 1).point_data["RTData"]
        self.assertEqual(int(functions.array_count(a, None, None)), 9261)

    def testMarksFollowModifications(self):
        before = float(functions.sum(self.rtdata))
        self.parts[0].point_data["RTData"][:] = 0
        self.parts[0].Modified()
        after = float(functions.sum(partitioned(self.parts).point_data["RTData"]))
        self.assertLess(after, before)

    def testBlankedPiecesSharePoints(self):
        # Blanking a point makes a ghost array that marks only that hidden
        # point, so the shared points still need marking.
        parts = [structured_piece(i, 4) for i in range(4)]
        hidden = []
        for part in parts:
            # The middle point is inside the piece, not on a shared face.
            extent = part.GetExtent()
            dims = [extent[2 * i + 1] - extent[2 * i] + 1 for i in range(3)]
            middle = (dims[0] // 2) + dims[0] * ((dims[1] // 2) + dims[1] * (dims[2] // 2))
            part.BlankPoint(middle)
            hidden.append(float(part.point_data["RTData"][middle]))
        a = partitioned(parts).point_data["RTData"]
        self.assertEqual(int(functions.array_count(a, None, None)), 9261 - 4)
        self.assertAlmostEqual(float(functions.sum(a)),
                               float(np.sum(self.whole, dtype=np.float64)) - np.sum(hidden),
                               delta=1)
        visible = np.sort(self.whole)
        for value in hidden:
            visible = np.delete(visible, np.searchsorted(visible, value))
        self.assertEqual(float(np.median(a)), float(np.median(visible)))

    def testGhostCellsSkipped(self):
        # The contour filter asks its input for a layer of ghost cells, so the
        # contours of the pieces overlap, and the overlap is marked as ghost
        # cells. functions.area() knows its dataset, so its sum skips them.
        whole = (vtkRTAnalyticSource() >> vtkContourFilter(contour_values=[200]))()
        expected = float(np.sum(functions.area(whole)))
        total = overlapping = 0.0
        for i in range(4):
            pipeline = vtkRTAnalyticSource() >> vtkContourFilter(contour_values=[200])
            pipeline.last.UpdatePiece(i, 4, 0)
            area = functions.area(pipeline.last.output)
            total += float(functions.sum(area))
            overlapping += float(np.sum(area))
        self.assertAlmostEqual(total, expected, places=3)
        self.assertGreater(overlapping, expected + 1)


if __name__ == "__main__":
    Testing.main([(TestFunctionsGhosts, "test")])
