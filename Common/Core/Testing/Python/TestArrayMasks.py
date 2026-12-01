# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Test that comparisons of VTK arrays give masks that behave like numpy's.

VTK has no bool array, so comparisons give numpy bool arrays. (An int8 VTK
array would not do: numpy takes an int8 index as integer indices, so
``a[a > 25]`` would pick elements 0 and 1 instead of the ones greater than
25.) Each case compares the VTK result with the same operation on the
materialized numpy array, for every array type, along with the operators
that combine masks (& | ^ ~) and divmod. SOA arrays, which used to hold
masks, are also checked against numpy for reductions and assignment.
"""

import sys
import warnings

try:
    import numpy as np
except ImportError:
    import vtkmodules.test.Testing
    print("This test requires numpy!")
    vtkmodules.test.Testing.skip()

from vtkmodules.vtkCommonCore import (
    VTK_SIGNED_CHAR,
    vtkAffineArray,
    vtkCompositeArray,
    vtkConstantArray,
    vtkDataArrayCollection,
    vtkDoubleArray,
    vtkIdTypeArray,
    vtkIndexedArray,
    vtkIntArray,
    vtkSOADataArrayTemplate,
    vtkStridedArray,
)
from vtkmodules.vtkCommonDataModel import vtkImageData
from vtkmodules.numpy_interface.vtk_partitioned_array import VTKPartitionedArray
from vtkmodules.util.numpy_support import (
    numpy_to_vtk, numpy_to_vtk_soa)

errors = 0


def check(condition, msg):
    global errors
    if not condition:
        print("ERROR:", msg)
        errors += 1


def outcome(func):
    """Return the result as an ndarray (a tuple of them for divmod), or the
    type of the exception."""
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            result = func()
            if isinstance(result, tuple):
                return tuple(np.asarray(r) for r in result)
            return np.asarray(result)
    except Exception as e:  # noqa: BLE001
        return type(e)


def compare(label, got, expected):
    """Compare two outcome() results: shape, dtype and values."""
    if isinstance(expected, tuple) and isinstance(got, tuple):
        check(len(got) == len(expected),
              f"{label}: {len(got)} results, numpy gives {len(expected)}")
        for i, (g, e) in enumerate(zip(got, expected)):
            compare(f"{label}[{i}]", g, e)
        return
    if isinstance(expected, (type, tuple)) or isinstance(got, (type, tuple)):
        check(got is expected, f"{label}: got {got}, numpy gives {expected}")
        return
    check(got.shape == expected.shape,
          f"{label}: shape {got.shape}, numpy gives {expected.shape}")
    check(got.dtype == expected.dtype,
          f"{label}: dtype {got.dtype}, numpy gives {expected.dtype}")
    if got.shape == expected.shape:
        check(np.array_equal(got, expected),
              f"{label}: values {got.tolist()}, numpy gives {expected.tolist()}")


VALUES = np.array([10., 20., 30., 40., 50.])


def aos():
    return vtkDoubleArray(VALUES.copy())


def soa():
    return numpy_to_vtk_soa([VALUES.copy()])


def affine():
    return vtkAffineArray[np.float64](5, slope=10, intercept=10)


def constant():
    return vtkConstantArray[np.float64](5, 30.0)


def strided():
    buffer = numpy_to_vtk(np.array([10, 0, 20, 0, 30, 0, 40, 0, 50, 0], dtype=np.float64))
    array = vtkStridedArray['float64']()
    array.ConstructBackend(buffer.GetBuffer(), 2, 1, 0)
    return array


def indexed():
    base = vtkDoubleArray(VALUES[::-1].copy())
    indexes = vtkIdTypeArray(np.array([4, 3, 2, 1, 0], dtype=np.int64))
    return vtkIndexedArray['float64'](indexes, base)


def composite():
    collection = vtkDataArrayCollection()
    collection.AddItem(vtkDoubleArray(VALUES[:2].copy()))
    collection.AddItem(vtkDoubleArray(VALUES[2:].copy()))
    array = vtkCompositeArray['float64']()
    array.SetNumberOfComponents(1)
    array.SetNumberOfTuples(5)
    array.ConstructBackend(collection)
    return array


def image():
    data = vtkImageData()
    data.SetDimensions(5, 1, 1)
    data.SetOrigin(10, 0, 0)
    data.SetSpacing(10, 1, 1)
    return data


def structured_axis():
    return image().points.data[:, 0]


def structured_points():
    return image().points.data


def partitioned():
    return VTKPartitionedArray([vtkDoubleArray(VALUES[:2].copy()),
                                vtkDoubleArray(VALUES[2:].copy())])


MAKERS = {
    "aos": aos,
    "soa": soa,
    "affine": affine,
    "constant": constant,
    "strided": strided,
    "indexed": indexed,
    "composite": composite,
    "structured axis": structured_axis,
    "structured points": structured_points,
    "partitioned": partitioned,
}

OPERATIONS = {
    "a > 25": lambda a: a > 25,
    "a <= 30": lambda a: a <= 30,
    "a == 30": lambda a: a == 30,
    "np.greater(a, 25)": lambda a: np.greater(a, 25),
    "a[a > 25]": lambda a: a[a > 25],
    "(a > 15) & (a < 45)": lambda a: (a > 15) & (a < 45),
    "(a < 15) | (a > 45)": lambda a: (a < 15) | (a > 45),
    "(a > 15) ^ (a > 35)": lambda a: (a > 15) ^ (a > 35),
    "~(a > 25)": lambda a: ~(a > 25),
    "a[(a > 15) & (a < 45)]": lambda a: a[(a > 15) & (a < 45)],
    "a[~(a > 25)]": lambda a: a[~(a > 25)],
    "np.logical_and(a > 15, a < 45)": lambda a: np.logical_and(a > 15, a < 45),
    "np.sum(a > 25)": lambda a: np.sum(a > 25),
    "np.nonzero(a > 25)": lambda a: np.nonzero(a > 25),
    "divmod(a, 7)": lambda a: divmod(a, 7),
}


def test_masks():
    for name, make in MAKERS.items():
        array = make()
        ref = np.array(array)
        for label, op in OPERATIONS.items():
            if name == "partitioned" and label.startswith("np.nonzero"):
                # Per-block nonzero results are tuples, which a partitioned
                # array cannot hold yet.
                continue
            compare(f"{name}: {label}", outcome(lambda: op(array)),
                    outcome(lambda: op(ref)))
        # A mask made from a VTK array indexes numpy arrays too.
        compare(f"{name}: ref[a > 25]", outcome(lambda: ref[array > 25]),
                outcome(lambda: ref[ref > 25]))
        # Combined with a numpy mask, either side first. (A partitioned
        # array on the left of any operator cannot take a full-length
        # ndarray yet.)
        if name != "partitioned":
            compare(f"{name}: (a > 15) & (ref < 45)",
                    outcome(lambda: (array > 15) & (ref < 45)),
                    outcome(lambda: (ref > 15) & (ref < 45)))
        compare(f"{name}: (ref > 15) & (a < 45)",
                outcome(lambda: (ref > 15) & (array < 45)),
                outcome(lambda: (ref > 15) & (ref < 45)))


def test_none_comparisons():
    """An array is never None: == and != with None give a bool, so
    ``if array != None:`` works, rather than comparing element by element."""
    for name, make in MAKERS.items():
        array = make()
        check((array == None) is False, f"{name}: array == None is {array == None!r}")  # noqa: E711
        check((array != None) is True, f"{name}: array != None is {array != None!r}")  # noqa: E711


def test_masks_are_quiet():
    """Using a single-component mask should not warn about materializing it.

    (A mask of a multi-component array is a multi-component SOA array, and
    numpy functions do materialize those.)
    """
    for name, make in MAKERS.items():
        array = make()
        if array.ndim != 1 or name == "partitioned":
            continue
        mask = array > 25
        with warnings.catch_warnings(record=True) as caught:
            warnings.simplefilter("always")
            np.nonzero(mask)
            np.count_nonzero(mask)
            np.array_equal(mask, mask)
            array[mask]
        caught = [w for w in caught if issubclass(w.category, UserWarning)
                  and "VTKSOAArray" in str(w.message)]
        check(not caught, f"{name}: mask warned: {[str(w.message) for w in caught]}")


def test_integer_bitwise():
    """On integer arrays, & | ^ ~ stay bitwise."""
    values = np.array([0, 1, 2, 3, 12], dtype=np.int32)
    array = vtkIntArray(values.copy())
    for label, op in {"a & 6": lambda a: a & 6, "a | 8": lambda a: a | 8,
                      "a ^ 5": lambda a: a ^ 5, "~a": lambda a: ~a,
                      "6 & a": lambda a: 6 & a}.items():
        compare(f"int32: {label}", outcome(lambda: op(array)),
                outcome(lambda: op(values)))


def test_masks_are_numpy_and_storage():
    data = image()
    data.point_data["x"] = VALUES
    x = data.point_data["x"]
    mask = x > 25
    check(type(mask) is np.ndarray and mask.dtype == np.bool_,
          f"mask is a {type(mask).__name__} of {mask.dtype}")
    combined = mask & (x < 45)
    check(type(combined) is np.ndarray and combined.dtype == np.bool_,
          f"a & b is a {type(combined).__name__}")
    two = vtkIntArray(np.array([[1, 1], [0, 1]], dtype=np.int32)) > 0
    compare("2-component comparison", outcome(lambda: two),
            outcome(lambda: np.array([[True, True], [False, True]])))

    # A mask can be stored. VTK has no bool array, so it is stored as signed
    # char 0 and 1, and reads back as int8.
    data.point_data["mask"] = mask
    stored = data.point_data["mask"]
    check(stored.GetDataType() == VTK_SIGNED_CHAR,
          f"stored mask has VTK type {stored.GetDataType()}")
    compare("stored mask", outcome(lambda: stored), mask.astype(np.int8))
    compare("x[stored mask as bool]", outcome(lambda: x[np.asarray(stored, dtype=bool)]),
            VALUES[VALUES > 25])



def soa_ints(values):
    """A 1- or 2-component SOA int32 array of values, and values as numpy."""
    values = np.array(values, dtype=np.int32)
    columns = [values] if values.ndim == 1 else [values[:, i].copy() for i in range(values.shape[1])]
    return numpy_to_vtk_soa(columns), values


def test_soa_reductions_and_broadcasting():
    """SOA reductions give numpy's result dtype, and ufuncs broadcast a 1-D
    operand along the components, as in numpy."""
    for dtype in (np.int8, np.int32):
        ref = np.array([[1, 1], [0, 1]], dtype=dtype)
        array = numpy_to_vtk_soa([ref[:, 0].copy(), ref[:, 1].copy()])
        for axis in (None, 0, 1):
            for f in (np.sum, np.mean, np.prod, np.std, np.var):
                compare(f"{dtype.__name__}: {f.__name__}(soa, axis={axis})",
                        outcome(lambda: f(array, axis=axis)), outcome(lambda: f(ref, axis=axis)))
            compare(f"{dtype.__name__}: np.add.reduce(soa, axis={axis})",
                    outcome(lambda: np.add.reduce(array, axis=axis)),
                    outcome(lambda: np.add.reduce(ref, axis=axis)))
    array, ref = soa_ints([[1, 1], [0, 1]])
    columns = np.array([0, 1], dtype=np.int32)
    compare("bitwise_and(soa, column selector)",
            outcome(lambda: np.bitwise_and(array, columns)), outcome(lambda: ref & columns))
    # Python operators pair a 1-D operand as long as the array with its tuples.
    tuples = np.array([1, 0], dtype=np.int32)
    compare("soa & per-tuple operand", outcome(lambda: array & tuples),
            outcome(lambda: ref & tuples[:, None]))


def test_soa_assignment():
    """Writing into an SOA array through masks and index arrays changes the
    VTK array, as in numpy."""
    array, _ = soa_ints([[1, 1], [0, 1]])
    np.copyto(array, 0)
    compare("copyto(soa, 0)", outcome(lambda: array), np.zeros((2, 2), np.int32))
    array, values = soa_ints([10, 20, 30])
    array[values < 15] = 1
    compare("soa[bool index] = 1", outcome(lambda: array), np.array([1, 20, 30], np.int32))
    array[np.array([1])] = 2
    compare("soa[int index] = 2", outcome(lambda: array), np.array([1, 2, 30], np.int32))
    two, _ = soa_ints([[1, 1], [0, 1]])
    two[np.array([True, False])] = [5, 6]
    compare("2-component soa[bool index] = per-component value", outcome(lambda: two),
            np.array([[5, 6], [0, 1]], np.int32))


def test_structured_axis_ufuncs():
    """The lazy path of structured axis arrays is only for elementwise ufuncs."""
    image2 = vtkImageData(dimensions=(2, 2, 1))
    x = image2.points.data[:, 0]
    xs = np.asarray(x)
    compare("matmul(x, x)", outcome(lambda: np.matmul(x, x)), outcome(lambda: np.matmul(xs, xs)))
    out = np.full(4, -1.0)
    result = np.add(x, x, out=out)
    check(result is out, "add(x, x, out=out) returns out")
    compare("add(x, x, out=out)", outcome(lambda: out), outcome(lambda: xs + xs))
    try:
        np.add.at(x, [0], 10)
    except TypeError:
        pass
    else:
        check(False, "add.at on a read-only axis array did not raise")


def test_high_dimensional_comparison():
    """A comparison broadcast to more than two dimensions stays a numpy array."""
    a = vtkIntArray(np.array([10, 20], dtype=np.int32))
    b = np.array([[[10, 20]], [[20, 10]]])
    compare("equal(a, 3-D)", outcome(lambda: np.equal(a, b)),
            outcome(lambda: np.equal(np.array([10, 20]), b)))


def test_bool_bytes():
    """A bool array holding other bytes than 1 for True stores 1."""
    b = np.frombuffer(bytes([0, 255]), dtype=np.bool_)
    for convert in (numpy_to_vtk, lambda x: numpy_to_vtk_soa([x])):
        array = convert(b)
        stored = np.asarray(array).view(np.int8)
        check(stored.tolist() == [0, 1], f"stored {stored.tolist()} for [False, True]")


def test_partitioned_divmod():
    """numpy.divmod of a partitioned array gives a quotient and a remainder."""
    p = VTKPartitionedArray([vtkIntArray(np.array([3], dtype=np.int32)),
                             vtkIntArray(np.array([5], dtype=np.int32))])
    for label, result in (("np.divmod", lambda: np.divmod(p, 2)), ("divmod", lambda: divmod(p, 2))):
        compare(label, outcome(result), outcome(lambda: np.divmod(np.array([3, 5], dtype=np.int32), 2)))


def test_soa_numpy_semantics():
    """numpy operations on SOA arrays give numpy's shapes and values, write
    into the array, or raise before writing."""
    def two():
        return soa_ints([[1, 1], [0, 1]])[0]
    ref = np.array([[1, 1], [0, 1]], dtype=np.int32)
    one, one_ref = soa_ints([1, 0, 0])
    column = np.array([[True], [False], [True]])
    compare("logical_and(soa, column)", outcome(lambda: np.logical_and(one, column)),
            outcome(lambda: np.logical_and(one_ref, column)))
    compare("matmul(soa, soa)", outcome(lambda: np.matmul(two(), two())),
            outcome(lambda: np.matmul(ref, ref)))
    for label, f in (("sum initial", lambda m: np.sum(m, initial=1)),
                     ("sum keepdims", lambda m: np.sum(m, axis=0, keepdims=True)),
                     ("sum where", lambda m: np.sum(m, where=np.array([[True, True],
                                                                       [False, False]])))):
        compare(label, outcome(lambda: f(two())), outcome(lambda: f(ref)))
    single, single_ref = soa_ints([1, 0])
    for axis in (0, 1):
        compare(f"sum(single-component soa, axis={axis})",
                outcome(lambda: np.sum(single, axis=axis)),
                outcome(lambda: np.sum(single_ref, axis=axis)))
    rows = np.array([True, False])
    m = two()
    m[rows] = [0]
    compare("soa[rows] = [0]", outcome(lambda: m), np.array([[0, 0], [0, 1]], np.int32))
    m = two()
    try:
        m[rows] = [0, 1, 0]
    except ValueError:
        pass
    else:
        check(False, "assigning 3 values to a 2-value selection was accepted")
    compare("failed assignment wrote nothing", outcome(lambda: m), ref)
    m = two()
    m[np.array([[True, True], [False, True]])] = [7, 8, 9]
    compare("soa[2-D mask] = values", outcome(lambda: m), np.array([[7, 8], [0, 9]], np.int32))
    m = two()
    np.place(m, np.ones((2, 2), bool), 0)
    compare("place(soa, ...)", outcome(lambda: m), np.zeros((2, 2), np.int32))
    a = numpy_to_vtk_soa([np.array([4.0]), np.array([2.0])])
    with np.errstate(invalid="raise"):
        compare("divide.reduce(axis=1)", outcome(lambda: np.divide.reduce(a, axis=1)),
                outcome(lambda: np.array([2.0])))


test_masks()
test_none_comparisons()
test_masks_are_quiet()
test_integer_bitwise()
test_masks_are_numpy_and_storage()
test_soa_reductions_and_broadcasting()
test_soa_assignment()
test_structured_axis_ufuncs()
test_high_dimensional_comparison()
test_bool_bytes()
test_partitioned_divmod()
test_soa_numpy_semantics()

if errors:
    print(f"\n{errors} error(s) found.")
    sys.exit(1)
else:
    print("All tests passed.")
