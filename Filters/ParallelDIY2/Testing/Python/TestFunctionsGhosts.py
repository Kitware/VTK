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

from vtkmodules.vtkCommonDataModel import vtkImageData, vtkPartitionedDataSet, vtkStructuredGrid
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

    def testPartialOwnership(self):
        # The left piece marks its copy of the first shared face. The
        # generator normally chooses that copy. Its poisoned values must
        # never contribute, and the other (unmarked) face still counts once.
        parts = []
        for i in range(3):
            image = vtkImageData()
            image.SetExtent(2*i, 2*i + 2, 0, 2, 0, 2)
            ghosts = np.zeros(27, dtype=np.uint8)
            if i == 0:
                ghosts[2::3] = 1
            image.point_data['vtkGhostType'] = ghosts
            image.point_data['v'] = np.where(ghosts, 1000, 1)
            parts.append(image)
        from vtkmodules.vtkFiltersGeneral import vtkDataSetTriangleFilter
        for pieces in (parts, [(p >> vtkDataSetTriangleFilter())() for p in parts]):
            a = partitioned(pieces).point_data['v']
            self.assertEqual(functions.array_count(a, None, None), 63)
            self.assertEqual(functions.sum(a), 63)

    def testPeeledGhostLayers(self):
        from vtkmodules.vtkFiltersGeneral import vtkDataSetTriangleFilter
        parts = []
        for i in range(4):
            source = vtkRTAnalyticSource()
            source.UpdatePiece(i, 4, 1)
            parts.append(source.GetOutput())
        for pieces in (parts, [(p >> vtkDataSetTriangleFilter())() for p in parts]):
            pds = partitioned(pieces)
            a = pds.point_data["RTData"]
            self.assertEqual(functions.array_count(a, None, None), len(self.whole))
            self.assertAlmostEqual(functions.sum(a), self.whole.sum(dtype=np.float64), delta=1)

    def testGlobalIdsSurvivePeeling(self):
        # Coincident faces with different global ids represent distinct points.
        from vtkmodules.vtkFiltersGeneral import vtkDataSetTriangleFilter
        from vtkmodules.util.numpy_support import numpy_to_vtkIdTypeArray
        parts = []
        for i in range(2):
            image = vtkImageData()
            image.SetExtent(2*i, 2*i + 2, 0, 2, 0, 2)
            grid = (image >> vtkDataSetTriangleFilter())()
            ids = numpy_to_vtkIdTypeArray(np.arange(27) + 27*i, deep=True)
            grid.GetPointData().SetGlobalIds(ids)
            grid.cell_data['vtkGhostType'] = np.zeros(grid.GetNumberOfCells(), dtype=np.uint8)
            grid.point_data['v'] = np.ones(27)
            parts.append(grid)
        pds = partitioned(parts)
        self.assertEqual(functions.sum(pds.point_data['v']), 54)
        self.assertIsNone(parts[0].GetPointData().GetGlobalIds().GetName())

    def testMultipleVisibleCopies(self):
        # Four pieces meet along an edge. The default owner's three edge
        # points are excluded, so exactly one of the other three copies wins.
        parts = []
        for i in range(4):
            image = vtkImageData()
            x, y = 2*(i % 2), 2*(i // 2)
            image.SetExtent(x, x + 2, y, y + 2, 0, 2)
            ghosts = np.zeros(27, dtype=np.uint8)
            if i == 0:
                ghosts[8::9] = 1
            image.point_data['vtkGhostType'] = ghosts
            image.point_data['v'] = np.where(ghosts, 1000, 1)
            parts.append(image)
        self.assertEqual(functions.sum(partitioned(parts).point_data['v']), 75)

    def testRejectMixedPartitions(self):
        pds = partitioned([piece(0, 2), structured_piece(1, 2)])
        a = pds.point_data['RTData']
        with self.assertRaisesRegex(ValueError, 'same dataset type'):
            functions.sum(a)

    def testAlignedArgumentsAndAxes(self):
        image = vtkImageData()
        image.SetDimensions(3, 3, 3)
        v = np.arange(1, 28)
        weights = np.arange(2, 29, dtype=float)
        image.point_data['v'] = v
        image.point_data['vec'] = np.column_stack((v, -v))
        image.point_data['w'] = weights
        hidden = np.zeros(27, dtype=np.uint8)
        hidden[-1] = 2
        image.point_data['vtkGhostType'] = hidden
        pds = partitioned([image])
        a, vec = pds.point_data['v'], pds.point_data['vec']
        kept = v[:-1]
        for w in (weights, pds.point_data['w']):
            self.assertEqual(np.average(a, axis=0, weights=w),
                             np.average(kept, weights=weights[:-1]))
            np.testing.assert_array_equal(np.bincount(a, weights=w),
                                          np.bincount(kept, weights=weights[:-1]))
            np.testing.assert_array_equal(np.histogram(a, bins=3, weights=w)[0],
                                          np.histogram(kept, bins=3, weights=weights[:-1])[0])
        np.testing.assert_allclose(np.average(vec, axis=0, weights=weights),
                                   np.average(np.column_stack((kept, -kept)),
                                              axis=0, weights=weights[:-1]))
        where = (v % 2 == 0)
        self.assertEqual(np.nansum(a, where=where), kept[where[:-1]].sum())
        expected = np.column_stack((kept, -kept))
        np.testing.assert_array_equal(np.nansum(vec, axis=-2, where=where[:, None]),
                                      expected[where[:-1]].sum(axis=0))
        for axis in (0, -1, (0,), (-1,)):
            self.assertEqual(np.nansum(a, axis=axis), kept.sum())
            self.assertEqual(np.sum(a, axis=axis), kept.sum())
        self.assertEqual(np.nanmean(vec, axis=(0, 1)), expected.mean())
        self.assertEqual(functions.count_per_block(a > 0).arrays[0], len(kept))
        image.point_data['vtkGhostType'] = np.full(27, 2, dtype=np.uint8)
        for bins in (5, 'auto'):
            got = np.histogram(a, bins=bins)
            ref = np.histogram([], bins=bins)
            for result, target in zip(got, ref):
                np.testing.assert_array_equal(result, target)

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
