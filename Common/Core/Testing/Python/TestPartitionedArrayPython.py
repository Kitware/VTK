# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Tests for the numpy-compatible surface of VTKPartitionedArray.

Covers the pieces VTKPartitionedArray shares with the VTKDataArrayMixin
based array wrappers: to_numpy(), the unary operators, truthiness, repr,
and the __array_function__ fallback for numpy functions that have no
partition-aware override.

Also checks that the partition-aware operations really are computed block
by block, by counting how often the whole array gets materialized.
"""

import gc
import sys
import warnings
import weakref

import numpy
from numpy.testing import assert_array_almost_equal, assert_array_equal

from vtkmodules.vtkCommonCore import vtkAOSDataArrayTemplate, vtkWeakReference
from vtkmodules.vtkCommonDataModel import (
    vtkDataObject,
    vtkImageData,
    vtkMultiBlockDataSet,
)
from vtkmodules.numpy_interface.utils import NoneArray
from vtkmodules.numpy_interface.vtk_partitioned_array import VTKPartitionedArray

errors = 0


def check(condition, msg):
    global errors
    if not condition:
        print("ERROR:", msg)
        errors += 1


def make_aos_array(values, ncomps=1):
    """Create an AOS array from a flat list of values."""
    arr = vtkAOSDataArrayTemplate['float64']()
    arr.SetNumberOfComponents(ncomps)
    arr.SetNumberOfTuples(len(values) // ncomps)
    for i, v in enumerate(values):
        arr.SetValue(i, v)
    return arr


# Count whole-array materializations. numpy.asarray() on an individual block
# is a zero-copy view of VTK memory and is deliberately not counted; only
# VTKPartitionedArray.__array__, which concatenates every block, is.
_ARRAY_CALLS = [0]
_ORIGINAL_ARRAY = VTKPartitionedArray.__array__


def _counting_array(self, dtype=None, copy=None):
    _ARRAY_CALLS[0] += 1
    return _ORIGINAL_ARRAY(self, dtype=dtype, copy=copy)


VTKPartitionedArray.__array__ = _counting_array


def call_and_count(func):
    """Return (result, number of whole-array materializations)."""
    _ARRAY_CALLS[0] = 0
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        result = func()
    return result, _ARRAY_CALLS[0]


def make_blocks(blocks, ncomps=1):
    """Build a partitioned array from a list of per-block value lists."""
    return VTKPartitionedArray(
        [make_aos_array(b, ncomps) for b in blocks])


BLOCK0 = [-1.0, 2.0, -3.0]
BLOCK1 = [4.0, -5.0]
FLAT = numpy.array(BLOCK0 + BLOCK1)


def make_partitioned():
    """Two-block partitioned array with no owning dataset."""
    return VTKPartitionedArray(
        [make_aos_array(BLOCK0), make_aos_array(BLOCK1)])


def make_composite_dataset():
    """A vtkMultiBlockDataSet with one scalar array spread over two blocks."""
    mb = vtkMultiBlockDataSet()
    for i, values in enumerate((BLOCK0, BLOCK1)):
        img = vtkImageData()
        img.SetDimensions(len(values), 1, 1)
        arr = make_aos_array(values)
        arr.SetName("scalars")
        img.GetPointData().AddArray(arr)
        mb.SetBlock(i, img)
    return mb


def test_to_numpy():
    """to_numpy() materializes every block into one ndarray."""
    array = make_partitioned()
    result = array.to_numpy()
    check(isinstance(result, numpy.ndarray), "to_numpy should return an ndarray")
    assert_array_almost_equal(result, FLAT)
    check(array.to_numpy(dtype=numpy.float32).dtype == numpy.float32,
          "to_numpy should honor the dtype argument")


def test_unary_operators():
    """Unary operators are applied per block and stay partitioned."""
    array = make_partitioned()
    for label, result, expected in (("neg", -array, -FLAT),
                                    ("pos", +array, FLAT),
                                    ("abs", abs(array), numpy.abs(FLAT))):
        check(isinstance(result, VTKPartitionedArray),
              f"unary {label} should return a VTKPartitionedArray")
        check(len(result.arrays) == 2,
              f"unary {label} should preserve the block count")
        assert_array_almost_equal(numpy.asarray(result), expected)


def test_unary_operators_with_none_array():
    """NoneArray blocks pass through the unary operators untouched."""
    array = VTKPartitionedArray([make_aos_array(BLOCK0), NoneArray])
    result = -array
    check(result.arrays[1] is NoneArray,
          "unary operators should leave NoneArray blocks alone")
    assert_array_almost_equal(numpy.asarray(result), -numpy.array(BLOCK0))


def test_unary_operators_propagate_metadata():
    """Unary operators carry dataset and association to the result."""
    mb = make_composite_dataset()
    array = mb.point_data["scalars"]
    result = -array
    check(result.dataset is array.dataset,
          "unary operators should propagate the dataset")
    check(result.association == vtkDataObject.POINT,
          "unary operators should propagate the association")


def test_bool():
    """Partitioned arrays are always truthy, like the other VTK arrays."""
    check(bool(make_partitioned()) is True,
          "a populated partitioned array should be truthy")
    check(bool(VTKPartitionedArray([])) is True,
          "an empty partitioned array should still be truthy")
    check(bool(VTKPartitionedArray([NoneArray])) is True,
          "an all-NoneArray partitioned array should still be truthy")
    check(bool(NoneArray) is False,
          "NoneArray should remain falsy so 'if array:' keeps working")


def test_repr():
    """repr() reports shape, dtype and block count without materializing."""
    check(repr(make_partitioned()) ==
          "VTKPartitionedArray(shape=(5,), dtype=float64, blocks=2)",
          "repr of a populated partitioned array")
    check(repr(VTKPartitionedArray([])) ==
          "VTKPartitionedArray(shape=(0,), dtype=None, blocks=0)",
          "repr of an empty partitioned array")
    check(repr(VTKPartitionedArray([NoneArray])) ==
          "VTKPartitionedArray(shape=(0,), dtype=None, blocks=1)",
          "repr of an all-NoneArray partitioned array")


def test_shape_of_empty():
    """numpy.shape() of an all-NoneArray array matches an empty one."""
    check(VTKPartitionedArray([]).shape == (0,),
          "shape of an empty partitioned array")
    check(VTKPartitionedArray([NoneArray]).shape == (0,),
          "shape of an all-NoneArray partitioned array")


def test_array_function_fallback():
    """Unregistered numpy functions materialize instead of raising."""
    array = make_partitioned()
    with warnings.catch_warnings(record=True) as caught:
        warnings.simplefilter("always")
        result = numpy.ravel(array)
    assert_array_almost_equal(result, numpy.ravel(FLAT))
    check(len(caught) == 1 and issubclass(caught[0].category, UserWarning),
          "the fallback should warn that all blocks are materialized")

    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        assert_array_almost_equal(numpy.diff(array), numpy.diff(FLAT))
        assert_array_almost_equal(numpy.reshape(array, (-1, 1)),
                                  numpy.reshape(FLAT, (-1, 1)))
        # composite arguments nested in a list
        assert_array_almost_equal(numpy.stack([array, array]),
                                  numpy.stack([FLAT, FLAT]))
        # composite argument in a position other than the first
        assert_array_equal(numpy.searchsorted(numpy.sort(FLAT), array),
                           numpy.searchsorted(numpy.sort(FLAT), FLAT))
        check(abs(numpy.linalg.norm(array) - numpy.linalg.norm(FLAT)) < 1e-9,
              "numpy.linalg.norm through the fallback")


def test_registered_overrides_take_priority():
    """Partition-aware overrides are still preferred over the fallback."""
    array = make_partitioned()
    with warnings.catch_warnings(record=True) as caught:
        warnings.simplefilter("always")
        clipped = numpy.clip(array, -1.0, 1.0)
        total = numpy.sum(array)
    check(not caught, "registered overrides should not warn about materializing")
    check(isinstance(clipped, VTKPartitionedArray),
          "numpy.clip should stay partitioned")
    assert_array_almost_equal(numpy.asarray(clipped), numpy.clip(FLAT, -1.0, 1.0))
    check(abs(total - FLAT.sum()) < 1e-9, "numpy.sum should stay partition-aware")


def test_dataset_is_weakly_referenced():
    """The array must not keep the composite dataset alive."""
    mb = make_composite_dataset()
    array = mb.point_data["scalars"]
    check(array.dataset is mb, "dataset should resolve while the composite is alive")
    check(isinstance(array.__dict__["_dataset"], vtkWeakReference),
          "the dataset back-pointer should be a vtkWeakReference")

    ref = weakref.ref(mb)
    del mb
    gc.collect()
    check(ref() is None, "the composite should be released when the caller drops it")
    check(array.dataset is None, "dataset should be None once the composite is gone")
    # The blocks are resolved during construction, so the data survives.
    assert_array_almost_equal(numpy.asarray(array), FLAT)
    check(abs(array.sum() - FLAT.sum()) < 1e-9,
          "reductions should still work once the composite is gone")


def test_dataset_holder_is_reused():
    """Re-assigning the dataset reuses the vtkWeakReference holder."""
    mb = make_composite_dataset()
    array = mb.point_data["scalars"]
    holder = array.__dict__["_dataset"]
    check(isinstance(holder, vtkWeakReference),
          "the first assignment should allocate a weak reference holder")

    other = make_composite_dataset()
    array.dataset = other
    check(array.__dict__["_dataset"] is holder,
          "re-assigning the dataset should reuse the existing holder")
    check(array.dataset is other, "the holder should point at the new dataset")

    # A None assignment drops the holder, so the next one has to allocate.
    array.dataset = None
    check(array.__dict__["_dataset"] is None,
          "assigning None should clear the back-pointer")
    array.dataset = mb
    check(isinstance(array.__dict__["_dataset"], vtkWeakReference),
          "assigning after a clear should allocate a new holder")
    check(array.dataset is mb, "the new holder should point at the dataset")

    # The reused holder must not have turned into a strong reference.
    ref = weakref.ref(mb)
    del mb
    gc.collect()
    check(ref() is None, "the composite should be released when the caller drops it")
    check(array.dataset is None, "dataset should be None once the composite is gone")


def test_temporary_composite_dataset():
    """Arrays taken from a temporary composite still resolve their blocks."""
    array = make_composite_dataset().point_data["scalars"]
    check(len(array.arrays) == 2, "both blocks should have been resolved")
    assert_array_almost_equal(numpy.asarray(array), FLAT)


def test_array_ufunc_protocol():
    """Unsupported ufunc calls return NotImplemented instead of raising."""
    array = make_partitioned()
    check(VTKPartitionedArray.__array_ufunc__(
              array, numpy.add, "reduce", array) is NotImplemented,
          "methods other than __call__ should return NotImplemented")
    check(VTKPartitionedArray.__array_ufunc__(
              array, numpy.add, "__call__", array, array,
              out=numpy.empty(len(FLAT))) is NotImplemented,
          "an out= argument should return NotImplemented")

    try:
        numpy.add.reduce(array)
        check(False, "numpy.add.reduce should raise")
    except TypeError:
        pass
    except NotImplementedError:
        check(False, "numpy.add.reduce should raise TypeError, not NotImplementedError")

    try:
        numpy.add(array, array, out=numpy.empty(len(FLAT)))
        check(False, "numpy.add with out= should raise")
    except TypeError:
        pass

    # Ordinary ufunc calls are unaffected.
    assert_array_almost_equal(numpy.asarray(numpy.add(array, array)), FLAT + FLAT)


def test_empty_composite():
    """Empty and all-NoneArray composites materialize as empty arrays."""
    for label, array in (("empty", VTKPartitionedArray([])),
                         ("all-NoneArray", VTKPartitionedArray([NoneArray, NoneArray]))):
        materialized = numpy.asarray(array)
        check(isinstance(materialized, numpy.ndarray) and materialized.shape == (0,),
              f"numpy.asarray() of an {label} composite should be an empty array")
        check(array.to_numpy().shape == (0,),
              f"to_numpy() of an {label} composite should be an empty array")
        check(array.shape == (0,), f"shape of an {label} composite")
        check(array.size == 0, f"size of an {label} composite")
    check(numpy.asarray(VTKPartitionedArray([]), dtype=numpy.int32).dtype == numpy.int32,
          "the empty path should honor the requested dtype")

    # A composite where only some blocks hold data still works.
    partial = VTKPartitionedArray([NoneArray, make_aos_array(BLOCK1)])
    assert_array_almost_equal(numpy.asarray(partial), numpy.array(BLOCK1))


def test_copy_matches_numpy_copy():
    """copy() and numpy.copy() agree, and both stay partitioned."""
    array = make_partitioned()
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        method_result = array.copy()
        function_result = numpy.copy(array)
    check(isinstance(method_result, VTKPartitionedArray),
          "copy() should return a VTKPartitionedArray")
    check(isinstance(function_result, VTKPartitionedArray),
          "numpy.copy() should return a VTKPartitionedArray")
    check(len(method_result.arrays) == 2, "copy() should preserve the block count")
    assert_array_almost_equal(numpy.asarray(method_result), FLAT)

    method_result.arrays[0][0] = 99.0
    check(numpy.asarray(array)[0] == BLOCK0[0], "copy() should not alias the original")


def test_size_and_default_arguments():
    """size is a plain int and the default block container is not shared."""
    check(type(make_partitioned().size) is int, "size should be a plain int")
    first, second = VTKPartitionedArray(), VTKPartitionedArray()
    check(first._arrays is not second._arrays,
          "the default arrays argument should not be shared between instances")


# Block layouts that put ties and extremes on block boundaries.
ARG_LAYOUTS = [
    [[3.0, 1.0, 4.0], [1.0, 5.0]],              # min tie spanning two blocks
    [[5.0, 5.0], [1.0, 9.0, 1.0]],              # min tie inside one block
    [[-2.0, 7.0], [0.0], [3.0, -2.0, 8.0]],     # min tie in blocks 1 and 3
    [[1.0]],                                    # single block
    [[2.0, 3.0], [], [4.0]],                    # empty block in the middle
]


def test_argreduce_is_block_wise():
    """argmin/argmax match numpy exactly without materializing."""
    for i, layout in enumerate(ARG_LAYOUTS):
        array = make_blocks(layout)
        reference = numpy.concatenate([numpy.array(b) for b in layout if b])
        for name in ("argmin", "argmax"):
            result, materialized = call_and_count(
                lambda name=name: getattr(numpy, name)(array))
            expected = getattr(numpy, name)(reference)
            check(result == expected,
                  f"layout {i}: numpy.{name}() gave {result}, expected {expected}")
            check(materialized == 0,
                  f"layout {i}: numpy.{name}() should not materialize")


def test_argreduce_axis_zero():
    """argmin/argmax over axis 0 of multi-component blocks."""
    array = make_blocks([[1.0, 9.0, 3.0, 4.0, 5.0, 6.0],
                         [0.0, 8.0, 2.0, 7.0, 1.0, 9.0]], ncomps=3)
    reference = numpy.asarray(array)
    for name in ("argmin", "argmax"):
        result, materialized = call_and_count(
            lambda name=name: getattr(numpy, name)(array, axis=0))
        assert_array_equal(result, getattr(numpy, name)(reference, axis=0))
        check(materialized == 0, f"numpy.{name}(axis=0) should not materialize")


def test_cumulative_is_block_wise():
    """cumsum/cumprod carry across blocks without materializing."""
    array = make_blocks([[1.0, 2.0, 3.0], [4.0, 5.0]])
    reference = numpy.asarray(array)
    for name in ("cumsum", "cumprod"):
        # axis=0 keeps the input shape, so the result stays partitioned.
        result, materialized = call_and_count(
            lambda name=name: getattr(numpy, name)(array, axis=0))
        check(isinstance(result, VTKPartitionedArray),
              f"numpy.{name}(axis=0) should stay partitioned")
        assert_array_almost_equal(numpy.asarray(result),
                                  getattr(numpy, name)(reference, axis=0))
        check(materialized == 0, f"numpy.{name}(axis=0) should not materialize")

        # axis=None flattens, so numpy semantics give one contiguous array.
        result, materialized = call_and_count(
            lambda name=name: getattr(numpy, name)(array))
        assert_array_almost_equal(result, getattr(numpy, name)(reference))
        check(materialized == 0, f"numpy.{name}() should not materialize")


def test_cumulative_with_none_array():
    """Cumulative scans skip NoneArray blocks but keep their slot."""
    array = VTKPartitionedArray([make_aos_array([1.0, 2.0, 3.0, 4.0, 5.0, 6.0], 3),
                                 NoneArray,
                                 make_aos_array([7.0, 8.0, 9.0], 3)])
    reference = numpy.asarray(array)
    result, materialized = call_and_count(lambda: numpy.cumsum(array, axis=0))
    check(result.arrays[1] is NoneArray, "cumsum should keep NoneArray blocks")
    assert_array_almost_equal(numpy.asarray(result),
                              numpy.cumsum(reference, axis=0))
    check(materialized == 0, "cumsum with a NoneArray block should not materialize")


def test_dot_is_block_wise():
    """dot reduces to per-block dot products when the operands line up."""
    a = make_blocks([[1.0, 2.0, 3.0], [4.0, 5.0]])
    b = make_blocks([[2.0, 0.0, 1.0], [1.0, 3.0]])
    expected = numpy.dot(numpy.asarray(a), numpy.asarray(b))

    result, materialized = call_and_count(lambda: numpy.dot(a, b))
    check(abs(result - expected) < 1e-9, "numpy.dot() of two partitioned arrays")
    check(materialized == 0, "numpy.dot() should not materialize aligned operands")

    result, materialized = call_and_count(lambda: a.dot(b))
    check(abs(result - expected) < 1e-9, "the dot() method should agree")
    check(materialized == 0, "the dot() method should not materialize")

    # Tuples times a matrix decomposes by block, so the result stays partitioned.
    vectors = make_blocks([[1.0, 0.0, 0.0, 0.0, 1.0, 0.0], [0.0, 0.0, 1.0]],
                          ncomps=3)
    matrix = numpy.array([[1.0, 2.0], [3.0, 4.0], [5.0, 6.0]])
    reference = numpy.dot(numpy.asarray(vectors), matrix)
    result, materialized = call_and_count(lambda: numpy.dot(vectors, matrix))
    check(isinstance(result, VTKPartitionedArray),
          "numpy.dot(partitioned, matrix) should stay partitioned")
    assert_array_almost_equal(numpy.asarray(result), reference)
    check(materialized == 0, "numpy.dot(partitioned, matrix) should not materialize")

    # Operands whose blocks do not line up still give the right answer.
    misaligned = VTKPartitionedArray([make_aos_array([1.0, 2.0]),
                                      make_aos_array([3.0, 4.0, 5.0])])
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        result = numpy.dot(a, misaligned)
    check(abs(result - numpy.dot(numpy.asarray(a),
                                 numpy.asarray(misaligned))) < 1e-9,
          "misaligned blocks should fall back and stay correct")


def test_norm_is_block_wise():
    """The default 2-norm sums per-block sums of squares."""
    for i, layout in enumerate(ARG_LAYOUTS[:3]):
        array = make_blocks(layout)
        reference = numpy.asarray(array)
        result, materialized = call_and_count(lambda: numpy.linalg.norm(array))
        check(abs(result - numpy.linalg.norm(reference)) < 1e-9,
              f"layout {i}: numpy.linalg.norm() value")
        check(materialized == 0,
              f"layout {i}: numpy.linalg.norm() should not materialize")

    # Other norms materialize but must still be right.
    array = make_blocks([[3.0, -4.0]])
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        check(abs(numpy.linalg.norm(array, ord=1) - 7.0) < 1e-9,
              "ord=1 should fall back correctly")


def test_reductions_are_block_wise():
    """The plain reductions never materialize the whole array."""
    array = make_blocks([[1.0, 2.0, 3.0], [4.0, 5.0]])
    reference = numpy.asarray(array)
    for name in ("sum", "mean", "min", "max", "std", "var", "prod",
                 "any", "all", "count_nonzero", "average"):
        result, materialized = call_and_count(
            lambda name=name: getattr(numpy, name)(array))
        check(materialized == 0, f"numpy.{name}() should not materialize")
        check(numpy.allclose(result, getattr(numpy, name)(reference)),
              f"numpy.{name}() value should match numpy")



def test_per_block_scalars():
    """A partitioned array of per-block scalars (e.g. max_per_block results)."""
    p = VTKPartitionedArray([numpy.float64(7.0), numpy.float64(17.0)])
    check(p.shape == (2,), f"per-block scalars: shape {p.shape}")
    check(len(p) == 2, "per-block scalars: len")
    check("shape=(2,)" in repr(p), f"per-block scalars: repr {p!r}")
    assert_array_equal(numpy.asarray(p), [7.0, 17.0])
    check(p[1] == 17.0, "per-block scalars: p[1]")
    assert_array_equal(numpy.asarray(p[::-1]), [17.0, 7.0])
    check(p.arrays[0] == 7.0 and numpy.ndim(p.arrays[0]) == 0,
          "per-block scalars: blocks stay scalars")
    q = VTKPartitionedArray([numpy.float64(1.0), NoneArray])
    check(q.shape == (1,), f"per-block scalars with NoneArray: shape {q.shape}")


def _blocks(p):
    return [b if b is NoneArray else numpy.asarray(b).tolist() for b in p.arrays]


def test_nonzero_is_block_wise():
    """nonzero/where give one partitioned array of local indices per dimension."""
    a = make_partitioned()          # [-1, 2, -3], [4, -5]
    for label, result in (("nonzero", numpy.nonzero(a > 0)),
                          ("where", numpy.where(a > 0)),
                          ("method", (a > 0).nonzero())):
        check(isinstance(result, tuple) and len(result) == 1,
              f"{label}: a tuple with one entry per dimension")
        check(isinstance(result[0], VTKPartitionedArray), f"{label}: partitioned")
        check(_blocks(result[0]) == [[1], [0]], f"{label}: {_blocks(result[0])}")
        check(_blocks(a[result]) == [[2.0], [4.0]], f"{label}: a[...] {_blocks(a[result])}")

    b = VTKPartitionedArray([make_aos_array(BLOCK0), NoneArray])
    idx = numpy.nonzero(b > 0)
    check(_blocks(idx[0]) == [[1], NoneArray], f"nonzero with NoneArray: {_blocks(idx[0])}")
    check(_blocks(b[idx]) == [[2.0], NoneArray], "indexing with NoneArray")


def test_nonzero_two_dimensional():
    """nonzero of a 2-D partitioned array: rows and columns, per block."""
    v = make_blocks([[1.0, -2.0, 3.0, -4.0], [-5.0, 6.0]], ncomps=2)
    rows, cols = numpy.nonzero(v > 0)
    check(_blocks(rows) == [[0, 1], [0]], f"2-D rows: {_blocks(rows)}")
    check(_blocks(cols) == [[0, 0], [1]], f"2-D cols: {_blocks(cols)}")
    check(_blocks(v[rows, cols]) == [[1.0, 3.0], [6.0]], f"2-D values: {_blocks(v[rows, cols])}")


def test_where_three_arguments():
    """where(condition, x, y) works block by block and stays partitioned."""
    a = make_partitioned()
    expected = numpy.where(FLAT > 0, FLAT, 0)
    result, n = call_and_count(lambda: numpy.where(a > 0, a, 0))
    check(isinstance(result, VTKPartitionedArray) and len(result.arrays) == 2,
          "where(c, x, y): partitioned like the input")
    check(n == 0, f"where(c, x, y) materialized the blocks {n} time(s)")
    assert_array_equal(numpy.asarray(result), expected)
    # x or y one value per tuple, as a plain array: cut at the block boundaries.
    other = numpy.arange(5.0) * 10
    assert_array_equal(numpy.asarray(numpy.where(a > 0, a, other)),
                       numpy.where(FLAT > 0, FLAT, other))
    # The condition as a plain array, x partitioned.
    assert_array_equal(numpy.asarray(numpy.where(FLAT > 0, a, -1.0)),
                       numpy.where(FLAT > 0, FLAT, -1.0))


def test_assign_through_nonzero():
    """a[nonzero(a)] = value assigns block by block, as on one array."""
    from vtkmodules.util.numpy_support import numpy_to_vtk
    for blocks in ([numpy_to_vtk(numpy.array([0, 2])), numpy_to_vtk(numpy.array([3, 0]))],
                   [numpy.array([0, 2]), numpy.array([3, 0])]):
        a = VTKPartitionedArray(blocks)
        a[numpy.nonzero(a)] = 9
        assert_array_equal(numpy.asarray(a), [0, 9, 9, 0])
        # One value per selected element, split between the blocks.
        a[numpy.where(a)] = [7, 8]
        assert_array_equal(numpy.asarray(a), [0, 7, 8, 0])
        # A partitioned value broadcasts like an array.
        a[numpy.nonzero(a)] = VTKPartitionedArray([numpy.array([5])])
        assert_array_equal(numpy.asarray(a), [0, 5, 5, 0])
        try:
            a[numpy.nonzero(a)] = [1, 2, 3]
        except ValueError:
            pass
        else:
            check(False, "assigning 3 values to 2 selected elements was accepted")
        # Selecting rows of a 2-D array, a value per component goes along
        # each row.
        v = VTKPartitionedArray([convert(numpy.array([[1, 2]])) for convert in
                                 (lambda x: x, numpy_to_vtk)])
        rows = VTKPartitionedArray([numpy.array([True]), numpy.array([True])])
        v[numpy.nonzero(rows)] = [7, 8]
        assert_array_equal(numpy.asarray(v), [[7, 8], [7, 8]])
    # Scalar blocks, such as per-block results, are replaced.
    from vtkmodules.util import functions
    s = functions.max_per_block(VTKPartitionedArray([numpy.array([1, 2]),
                                                     numpy.array([3, 4])]))
    s[numpy.nonzero(s)] = 0
    assert_array_equal(numpy.asarray(s), [0, 0])


def test_nonzero_masked_and_scalar_blocks():
    """nonzero leaves out masked values, and takes scalar blocks as one value."""
    m = VTKPartitionedArray([numpy.ma.array([3, 4], mask=[True, False])])
    check(_blocks(numpy.nonzero(m)[0]) == [[1]], "nonzero of a masked block")
    from vtkmodules.util import functions
    s = functions.max_per_block(VTKPartitionedArray([numpy.array([0, 2]),
                                                     numpy.array([3, 0])]))
    idx = numpy.nonzero(s)
    check(_blocks(idx[0]) == [[0], [0]], f"nonzero of scalar blocks: {_blocks(idx[0])}")
    assert_array_equal(numpy.asarray(s[idx]), [2, 3])
    # Blocks of Python numbers, and arrays without data.
    p = VTKPartitionedArray([1, 2])
    check(p[0] == 1, "p[0] of Python numbers")
    assert_array_equal(numpy.asarray(p[numpy.nonzero(p)]), [1, 2])
    for empty in (VTKPartitionedArray([]), VTKPartitionedArray([NoneArray])):
        check(numpy.asarray(empty[numpy.nonzero(empty)]).size == 0,
              "nonzero selection of an array without data")
        indices = numpy.asarray(numpy.nonzero(empty)[0])
        check(indices.dtype == numpy.intp, f"empty nonzero indices: {indices.dtype}")


def test_where_like_one_array():
    """where gives numpy's result for the whole arrays, also when the blocks
    don't line up or the condition doesn't run along the tuples."""
    c = VTKPartitionedArray([numpy.array([True]), numpy.array([False, True])])
    v = VTKPartitionedArray([numpy.array([7, 8]), numpy.array([9])])
    assert_array_equal(numpy.asarray(numpy.where(c, v, 0)), [7, 0, 9])
    c = VTKPartitionedArray([numpy.array([True]), numpy.array([False])])
    v = VTKPartitionedArray([numpy.array([7, 8])])
    assert_array_equal(numpy.asarray(numpy.where(c, v, 0)), [7, 0])
    # A 1-D condition chooses columns of a 2-D array.
    x = numpy.array([[1, 2], [3, 4]])
    assert_array_equal(numpy.asarray(numpy.where(c, x, 0)), [[1, 0], [3, 0]])


def test_where_mixed_dtypes():
    """where takes its result dtype from the whole arrays, not each block."""
    a = VTKPartitionedArray([numpy.array([0], numpy.int8), numpy.array([0], numpy.int64)])
    flat = numpy.concatenate([numpy.array([0], numpy.int8), numpy.array([0], numpy.int64)])
    for result, expected in ((numpy.where(False, a, 300), numpy.where(False, flat, 300)),
                             (numpy.where(a == 0, 300, a), numpy.where(flat == 0, 300, flat))):
        assert_array_equal(numpy.asarray(result), expected)


def test_assign_through_nonzero_like_numpy():
    """Assigning through nonzero() matches numpy on the concatenated blocks."""
    from vtkmodules.util.numpy_support import numpy_to_vtk_soa
    from vtkmodules.vtkCommonCore import vtkConstantArray
    # A numpy block followed by an SOA block.
    a = VTKPartitionedArray([numpy.array([1, 0]), numpy_to_vtk_soa([numpy.array([0, 2])])])
    a[numpy.nonzero(a)] = 9
    assert_array_equal(numpy.asarray(a), [9, 0, 0, 9])
    # Elements of a 2-D SOA block.
    soa = numpy_to_vtk_soa([numpy.array([1.0, 0.0]), numpy.array([0.0, 5.0])])
    v = VTKPartitionedArray([numpy.array([[0.0, 2.0]]), soa])
    v[numpy.nonzero(v)] = -1
    assert_array_equal(numpy.asarray(v), [[0, -1], [-1, 0], [0, -1]])
    # A block that can't be written leaves the others as they were.
    a = VTKPartitionedArray([numpy.array([1, 0, 2]), vtkConstantArray['int64']((2, 1), 3)])
    try:
        a[numpy.nonzero(a)] = 9
    except TypeError:
        pass
    else:
        check(False, "assigning into a constant array was accepted")
    assert_array_equal(a.arrays[0], [1, 0, 2])
    # The value is read before any block is written, even if it is a block.
    a = VTKPartitionedArray([numpy.array([0, 2]), numpy.array([0, 3])])
    a[numpy.nonzero(a)] = a.arrays[0]
    assert_array_equal(numpy.asarray(a), [0, 0, 0, 2])
    # Extra leading dimensions of length 1, as numpy accepts them.
    a = VTKPartitionedArray([numpy.array([0, 2]), numpy.array([3, 0])])
    a[numpy.nonzero(a)] = [[7, 8]]
    assert_array_equal(numpy.asarray(a), [0, 7, 8, 0])
    # Masked values stay masked.
    m = VTKPartitionedArray([numpy.ma.array([1, 0, 2]), numpy.ma.array([3, 0])])
    m[numpy.nonzero(m)] = numpy.ma.masked
    check([numpy.ma.getmaskarray(b).tolist() for b in m.arrays]
          == [[True, False, True], [True, False]], "assigning numpy.ma.masked")


def test_failed_assignment_restores_soa_block():
    """A value that fails to convert partway through an SOA block, written
    one component at a time, leaves the block as it was."""
    from vtkmodules.util.numpy_support import numpy_to_vtk_soa
    soa = numpy_to_vtk_soa([numpy.array([1.0, 0.0]), numpy.array([0.0, 2.0])])
    p = VTKPartitionedArray([soa])
    try:
        p[numpy.nonzero(p)] = [7, "invalid"]
        check(False, "assigning [7, 'invalid'] didn't raise")
    except ValueError:
        pass
    assert_array_equal(numpy.asarray(soa), [[1.0, 0.0], [0.0, 2.0]])


def test_assign_partitioned_masked_value():
    """A partitioned value keeps the masks of its blocks, as the same
    masked array would."""
    for value in (numpy.ma.array([9.0, 8.0], mask=[True, False]),
                  VTKPartitionedArray([numpy.ma.array([9.0], mask=[True]),
                                       numpy.ma.array([8.0])])):
        p = VTKPartitionedArray([numpy.ma.array([1.0, 2.0])])
        p[numpy.nonzero(p)] = value
        block = p.arrays[0]
        check(numpy.ma.getmaskarray(block).tolist() == [True, False]
              and block[1] == 8.0,
              f"assigning {type(value).__name__}: {block!r}")


def test_size_of_python_scalar_blocks():
    """Python numbers count as one element each, like numpy scalars."""
    from vtkmodules.util import functions
    p = VTKPartitionedArray([2, 3])
    check(p.size == 2, f"size of [2, 3] is {p.size}")
    check(numpy.mean(p) == 2.5, f"numpy.mean of [2, 3] is {numpy.mean(p)}")
    check(functions.mean(p) == 2.5, f"functions.mean of [2, 3] is {functions.mean(p)}")
    q = VTKPartitionedArray([numpy.array([[1, 2], [3, 4]]), 5.0, NoneArray])
    check(q.size == 5, f"size of mixed blocks is {q.size}")


def test_setitem_scalar_and_1d_blocks():
    """The ordinary setters write scalar blocks, which stay scalars, and
    integer indices write 1-D blocks."""
    def scalars():
        return VTKPartitionedArray([numpy.float64(2), numpy.float64(3)])
    for label, assign, expected in (
            ("p[0] = 9", lambda p: p.__setitem__(0, 9), [9, 3]),
            ("p[-1] = 9", lambda p: p.__setitem__(-1, 9), [2, 9]),
            ("p[:] = 9", lambda p: p.__setitem__(slice(None), 9), [9, 9]),
            ("p[[1]] = 9", lambda p: p.__setitem__([1], 9), [2, 9]),
            ("p[mask] = 9", lambda p: p.__setitem__(numpy.array([True, False]), 9), [9, 3]),
            ("p[p > 2] = 9", lambda p: p.__setitem__(p > 2, 9), [2, 9])):
        p = scalars()
        assign(p)
        check([float(b) for b in p.arrays] == expected
              and all(numpy.ndim(b) == 0 for b in p.arrays),
              f"{label} on scalar blocks gives {p.arrays}")
    p = scalars()
    try:
        p[5] = 9
        check(False, "p[5] = 9 on 2 scalar blocks didn't raise")
    except IndexError:
        pass
    check([float(b) for b in p.arrays] == [2, 3] and numpy.ndim(p.arrays[0]) == 0,
          f"a failed assignment changed the scalar blocks: {p.arrays}")

    from vtkmodules.util.numpy_support import numpy_to_vtk
    p = VTKPartitionedArray([numpy.array([1.0, 2.0]), numpy_to_vtk(numpy.array([3.0, 4.0]))])
    p[0] = 9
    p[3] = 7
    assert_array_equal(numpy.asarray(p), [9, 2, 3, 7])
    p = VTKPartitionedArray([numpy.array([[1, 2], [3, 4]]), numpy.array([[5, 6]])])
    p[2, 1] = 0
    p[0] = 9
    assert_array_equal(numpy.asarray(p), [[9, 9], [3, 4], [5, 0]])


def test_implicit_blocks_stay_implicit():
    """shape, len and scalar indexing don't compute an implicit block's values."""
    from vtkmodules.vtkCommonCore import vtkConstantArray
    from vtkmodules.numpy_interface.vtk_constant_array import VTKConstantArray
    calls = [0]
    original = VTKConstantArray.__array__

    def counting(self, *args, **kwargs):
        calls[0] += 1
        return original(self, *args, **kwargs)

    VTKConstantArray.__array__ = counting
    try:
        p = VTKPartitionedArray([vtkConstantArray['float64']((8, 1), 3)])
        check(p.shape == (8,) and len(p) == 8 and p[0] == 3, "implicit block values")
    finally:
        VTKConstantArray.__array__ = original
    check(calls[0] == 0, f"implicit block computed {calls[0]} time(s)")


def _split(values, sizes, ncomps):
    """A partitioned array of the tuples in *values*, *sizes* tuples per block."""
    blocks, start = [], 0
    for size in sizes:
        blocks.append(make_aos_array(values[start * ncomps:(start + size) * ncomps], ncomps))
        start += size
    return VTKPartitionedArray(blocks)


def test_operators_match_one_array():
    """Operators give what they give on one VTK array with all the tuples,
    however the tuples are split into blocks."""
    import operator
    ops = (operator.add, operator.sub, operator.mul, operator.truediv,
           operator.lt, operator.eq)
    for ncomps in (1, 3):
        values = [float(i) - 4.0 for i in range(5 * ncomps)]
        whole = make_aos_array(values, ncomps)
        operands = [2.0, numpy.arange(5.0) + 1, list(numpy.arange(5.0) + 1),
                    numpy.arange(5.0 * ncomps).reshape(numpy.asarray(whole).shape) + 1]
        if ncomps == 3:
            # One value per component, and an array as long as a block.
            operands += [numpy.array([1.0, 2.0, 3.0]), numpy.array([[1.0, 2.0, 3.0]])]
        for sizes in ((3, 2), (2, 3), (1, 1, 3)):
            p = _split(values, sizes, ncomps)
            for op in ops:
                for other in operands:
                    for label, got, expected in (
                            ("forward", lambda: op(p, other), lambda: op(whole, other)),
                            ("reflected", lambda: op(other, p), lambda: op(other, whole))):
                        try:
                            ref = numpy.asarray(expected())
                        except (ValueError, TypeError):
                            continue  # numpy can't do it on one array either
                        try:
                            res = numpy.asarray(got())
                        except Exception as e:
                            check(False, f"{op.__name__} {label} {sizes} {ncomps} comps "
                                         f"with {type(other).__name__} "
                                         f"{numpy.shape(other)}: {type(e).__name__}: {e}")
                            continue
                        check(res.shape == ref.shape and numpy.array_equal(res, ref),
                              f"{op.__name__} {label} {sizes} {ncomps} comps with "
                              f"{type(other).__name__} {numpy.shape(other)}")


def test_operators_with_none_array():
    """A full-length array lines up with the blocks that hold data."""
    p = VTKPartitionedArray([make_aos_array(BLOCK0), NoneArray, make_aos_array(BLOCK1)])
    other = numpy.arange(5.0)
    result = p + other
    check(result.arrays[1] is NoneArray, "operator with NoneArray block: stays NoneArray")
    assert_array_equal(numpy.asarray(result), FLAT + other)
    assert_array_equal(numpy.asarray(other + p), FLAT + other)


def test_per_block_results():
    """Per-block results hold one value or one row per block, not tuples, so
    they pair block by block: mean_per_block() divides the sums of a block
    by its count."""
    from vtkmodules.util import functions
    p = VTKPartitionedArray([make_aos_array(list(range(9)), 3),
                             make_aos_array(list(range(6)), 3)])
    blocks = [numpy.arange(9.0).reshape(3, 3), numpy.arange(6.0).reshape(2, 3)]
    for axis in (None, 0):
        means = functions.mean_per_block(p, axis=axis)
        for got, block in zip(means.arrays, blocks):
            assert_array_almost_equal(got, numpy.mean(block, axis=axis))
    sums = functions.sum_per_block(p, axis=0)
    counts = functions.count_per_block(p, axis=0)
    for result in (sums / counts, numpy.divide(sums, counts)):
        for got, block in zip(result.arrays, blocks):
            assert_array_almost_equal(got, numpy.mean(block, axis=0))


def test_per_block_results_with_tuples():
    """Per-block results pair with the blocks of a partitioned array, even
    when they are as long as its tuples: the means of 3-component tuples in
    2 blocks hold 6 values, as many as 6 tuples. A per-block result goes
    with the components of its block, also in a block with 3 tuples."""
    from vtkmodules.util import functions
    values = list(numpy.arange(18.0) ** 2)
    for sizes in ((4, 2), (3, 2, 1), (6,)):
        p = _split(values, sizes, 3)
        blocks = [numpy.asarray(b) for b in p.arrays]
        for axis in (None, 0):
            means = functions.mean_per_block(p, axis=axis)
            expected = [b - numpy.mean(b, axis=axis) for b in blocks]
            for label, result in (("operator", p - means),
                                  ("ufunc", numpy.subtract(p, means))):
                check(isinstance(result, VTKPartitionedArray),
                      f"{label} {sizes} axis={axis}: partitioned")
                for got, block in zip(result.arrays, expected):
                    assert_array_almost_equal(got, block)
            for got, block in zip((means - p).arrays, expected):
                assert_array_almost_equal(got, -block)
        # A where= mask goes with the components too.
        means = functions.mean_per_block(p, axis=0)
        where = numpy.array([True, False, True])
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)  # where without out
            result = numpy.subtract(p, means, where=where)
        for got, block in zip(result.arrays, blocks):
            assert_array_almost_equal(numpy.asarray(got)[:, where],
                                      (block - numpy.mean(block, axis=0))[:, where])
        # Results computed from per-block results are per-block results too.
        means = functions.mean_per_block(p, axis=0)
        twice = means * 2
        for got, block in zip((p - twice / 2).arrays, blocks):
            assert_array_almost_equal(got, block - numpy.mean(block, axis=0))
        for got, block in zip((p - numpy.negative(-means)).arrays, blocks):
            assert_array_almost_equal(got, block - numpy.mean(block, axis=0))
        # An array that isn't partitioned goes to every block whole.
        shifted = means - numpy.array([1.0, 2.0, 3.0])
        for got, block in zip(shifted.arrays, blocks):
            assert_array_almost_equal(got, numpy.mean(block, axis=0) - [1.0, 2.0, 3.0])
    # A partitioned array split differently, with as many tuples, pairs by
    # tuple.
    a = _split(values, (4, 2), 3)
    b = _split(values, (2, 4), 3)
    assert_array_equal(numpy.asarray(a + b), 2 * numpy.reshape(values, (6, 3)))


def test_operands_like_one_array():
    """Operands of every kind give what they give with one array."""
    # Blocks that are plain ndarrays, as where() makes: one value per tuple
    # goes with each row of a 2-D operand.
    p = VTKPartitionedArray([numpy.array([1, 2])])
    x = numpy.array([[10, 20], [30, 40]])
    assert_array_equal(numpy.asarray(p + x), [[11, 21], [32, 42]])
    # A masked operand keeps its mask.
    m = numpy.ma.array([10, 20], mask=[True, False])
    result = (p + m).arrays[0]
    check(numpy.ma.getmaskarray(result).tolist() == [True, False], "operator keeps the mask")
    result = numpy.add(VTKPartitionedArray([numpy.array([1.0, 2.0]), numpy.array([3.0])]),
                       numpy.ma.array([1.0, 2.0, 3.0], mask=[True, False, False]))
    check(numpy.ma.getmaskarray(result.arrays[0]).tolist() == [True, False],
          "ufunc keeps the mask")
    # The result's shape doesn't depend on the blocks, and invalid operands
    # raise as with one array.
    whole = make_aos_array([1.0, 2.0, 3.0, 4.0])
    split = _split([1.0, 2.0, 3.0, 4.0], (2, 2), 1)
    column = numpy.array([[10.0], [20.0]])
    for label, got, expected in (("operator", lambda: split + column, lambda: whole + column),
                                 ("ufunc", lambda: numpy.add(split, column),
                                  lambda: numpy.add(numpy.asarray(whole), column))):
        res, ref = numpy.asarray(got()), numpy.asarray(expected())
        check(res.shape == ref.shape and numpy.array_equal(res, ref),
              f"{label} with a column: {res.shape}, expected {ref.shape}")
        for bad in (lambda: split + numpy.array([10.0, 20.0]),
                    lambda: numpy.add(split, numpy.array([10.0, 20.0]))):
            try:
                bad()
            except ValueError:
                pass
            else:
                check(False, f"{label}: an operand that doesn't broadcast was accepted")


def test_operands_like_one_array_more():
    """Generalized ufuncs, masks on either side, operands partitioned
    differently, sequences and where=."""
    from vtkmodules.util.numpy_support import numpy_to_vtk
    p = VTKPartitionedArray([numpy.array([[1, 2], [3, 4]]), numpy.array([[5, 6], [7, 8]])])
    m = numpy.array([[1, 0, 1], [0, 1, 1]])
    assert_array_equal(numpy.asarray(numpy.matmul(p, m)), numpy.matmul(numpy.asarray(p), m))
    # A masked block, and masked operands with ndarray and VTK blocks.
    masked = VTKPartitionedArray([numpy.ma.array([1, 2], mask=[True, False])])
    result = (masked + numpy.array([[10, 20], [30, 40]])).arrays[0]
    check(numpy.ma.getmaskarray(result).tolist() == [[True, True], [False, False]],
          "masked block keeps its mask")
    q = VTKPartitionedArray([numpy.array([1, 2]), numpy.array([3, 4])])
    result = q + numpy.ma.array([[10], [20]], mask=[[True], [False]])
    check(numpy.ma.getmaskarray(result)[0].all() and not numpy.ma.getmaskarray(result)[1].any(),
          "masked column operand keeps its mask")
    v = VTKPartitionedArray([numpy_to_vtk(numpy.array([1, 2])), numpy_to_vtk(numpy.array([3, 4]))])
    result = v + numpy.ma.array([10, 20, 30, 40], mask=[True, False, True, False])
    check([numpy.ma.getmaskarray(b).tolist() for b in result.arrays] == [[True, False], [True, False]],
          "masked operand with VTK blocks keeps its mask")
    # Partitioned differently: paired by tuple, not by block.
    a = VTKPartitionedArray([numpy.array([1]), numpy.array([2, 3])])
    b = VTKPartitionedArray([numpy.array([10, 20]), numpy.array([30])])
    assert_array_equal(numpy.asarray(a + b), [11, 22, 33])
    assert_array_equal(numpy.asarray(numpy.add(a, b)), [11, 22, 33])
    # A range, and a where= mask with one entry per tuple.
    assert_array_equal(numpy.asarray(q + range(4)), [1, 3, 5, 7])
    assert_array_equal(numpy.asarray(numpy.add(q, 1, where=numpy.ones(4, bool))), [2, 3, 4, 5])


def test_operators_keep_implicit_arrays():
    """An implicit operand isn't expanded when one block holds all the tuples."""
    from vtkmodules.vtkCommonCore import vtkConstantArray
    from vtkmodules.numpy_interface.vtk_constant_array import VTKConstantArray
    calls = [0]
    original = VTKConstantArray.__array__

    def counting(self, *args, **kwargs):
        calls[0] += 1
        return original(self, *args, **kwargs)

    VTKConstantArray.__array__ = counting
    try:
        c = vtkConstantArray['float64']((8, 1), 3)
        result = (VTKPartitionedArray([c]) + c).arrays[0]
    finally:
        VTKConstantArray.__array__ = original
    check(isinstance(result, VTKConstantArray), f"constant + constant is {type(result).__name__}")
    check(calls[0] == 0, f"constant operand computed {calls[0]} time(s)")

test_to_numpy()
test_unary_operators()
test_unary_operators_with_none_array()
test_unary_operators_propagate_metadata()
test_bool()
test_repr()
test_shape_of_empty()
test_array_function_fallback()
test_registered_overrides_take_priority()
test_dataset_is_weakly_referenced()
test_dataset_holder_is_reused()
test_temporary_composite_dataset()
test_array_ufunc_protocol()
test_empty_composite()
test_copy_matches_numpy_copy()
test_size_and_default_arguments()
test_argreduce_is_block_wise()
test_argreduce_axis_zero()
test_cumulative_is_block_wise()
test_cumulative_with_none_array()
test_dot_is_block_wise()
test_norm_is_block_wise()
test_reductions_are_block_wise()
test_per_block_scalars()
test_nonzero_is_block_wise()
test_nonzero_two_dimensional()
test_where_three_arguments()
test_assign_through_nonzero()
test_nonzero_masked_and_scalar_blocks()
test_where_like_one_array()
test_where_mixed_dtypes()
test_assign_through_nonzero_like_numpy()
test_implicit_blocks_stay_implicit()
test_failed_assignment_restores_soa_block()
test_assign_partitioned_masked_value()
test_size_of_python_scalar_blocks()
test_setitem_scalar_and_1d_blocks()
test_operators_match_one_array()
test_operators_with_none_array()
test_per_block_results()
test_per_block_results_with_tuples()
test_operands_like_one_array()
test_operators_keep_implicit_arrays()
test_operands_like_one_array_more()

if errors:
    print(f"\n{errors} error(s) found!")
    sys.exit(1)
else:
    print("All tests passed.")
