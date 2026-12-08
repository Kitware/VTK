# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Comprehensive tests for VTKAOSArray mixin."""

from vtkmodules.vtkCommonCore import (
    vtkFloatArray, vtkDoubleArray,
    vtkIntArray, vtkUnsignedIntArray,
    vtkShortArray, vtkUnsignedShortArray,
    vtkSignedCharArray, vtkUnsignedCharArray,
    vtkLongLongArray, vtkUnsignedLongLongArray,
    vtkIdTypeArray,
    vtkDataArray,
)
import sys

try:
    import numpy as np
except ImportError:
    import vtkmodules.test.Testing
    print("This test requires numpy!")
    vtkmodules.test.Testing.skip()

from vtkmodules.numpy_interface.vtk_aos_array import VTKAOSArray
from vtkmodules.numpy_interface.vtk_soa_array import VTKSOAArray
from vtkmodules.util.numpy_support import numpy_to_vtk, vtk_to_numpy

errors = 0


def check(condition, msg):
    global errors
    if not condition:
        print("ERROR:", msg)
        errors += 1


def make_aos(n_tuples=5, n_comps=3, dtype=np.float64):
    """Helper: create an AOS array with known data."""
    data = np.arange(n_tuples * n_comps, dtype=dtype).reshape(n_tuples, n_comps)
    vtk_arr = numpy_to_vtk(data)
    vtk_arr.SetName("test")
    return vtk_arr, data


def make_aos_1comp(n_tuples=10, dtype=np.float64):
    """Helper: create a 1-component AOS array."""
    data = np.arange(n_tuples, dtype=dtype)
    vtk_arr = numpy_to_vtk(data)
    vtk_arr.SetName("test1d")
    return vtk_arr, data


# -------------------------------------------------------------------
# 1. Override registration — concrete types
# -------------------------------------------------------------------
def test_override_concrete():
    concrete_classes = [
        vtkFloatArray, vtkDoubleArray,
        vtkIntArray, vtkUnsignedIntArray,
        vtkShortArray, vtkUnsignedShortArray,
        vtkSignedCharArray, vtkUnsignedCharArray,
        vtkLongLongArray, vtkUnsignedLongLongArray,
        vtkIdTypeArray,
    ]
    for cls in concrete_classes:
        a = cls()
        check(isinstance(a, VTKAOSArray),
              f"{cls.__name__}() should be VTKAOSArray instance, got {type(a).__name__}")
        check(isinstance(a, vtkDataArray),
              f"{cls.__name__}() should still be a vtkDataArray")
    print("  test_override_concrete PASSED")

test_override_concrete()


# -------------------------------------------------------------------
# 2. Template access
# -------------------------------------------------------------------
def test_template_access():
    from vtkmodules.vtkCommonCore import vtkAOSDataArrayTemplate
    for dt in [np.float32, np.float64, np.int32, np.int64]:
        a = vtkAOSDataArrayTemplate[dt]()
        check(isinstance(a, VTKAOSArray),
              f"vtkAOSDataArrayTemplate[{dt}]() should be VTKAOSArray")
    print("  test_template_access PASSED")

test_template_access()


# -------------------------------------------------------------------
# 2b. Override registration — dedup of aliased dtype strings
# -------------------------------------------------------------------
def test_template_override_dedup():
    from vtkmodules.vtkCommonCore import vtkAOSDataArrayTemplate
    from vtkmodules.numpy_interface._vtk_array_mixin import register_template_overrides

    # Registered class names must use the sized dtype name on every platform,
    # even where a pythonic alias ('int', 'uint') resolves to the same
    # underlying instantiation (e.g. long == int on Windows).
    for np_dt, expected in [(np.int32, 'VTKAOSArray_int32'),
                            (np.uint32, 'VTKAOSArray_uint32'),
                            (np.float32, 'VTKAOSArray_float32'),
                            (np.float64, 'VTKAOSArray_float64')]:
        a = vtkAOSDataArrayTemplate[np_dt]()
        check(type(a).__name__ == expected,
              f"vtkAOSDataArrayTemplate[{np_dt.__name__}]() class name should be "
              f"{expected}, got {type(a).__name__}")

    # Each underlying class must be overridden exactly once even when two
    # dtype strings alias to the same instantiation. Simulate the Windows
    # long == int case with a fake template so this is testable everywhere.
    class FakeMixin:
        """fake mixin"""

    calls = []

    def make_fake(name):
        return type(name, (), {
            'override': classmethod(lambda cls, sub: calls.append((cls, sub))),
        })

    shared_int = make_fake('FakeInt')
    shared_uint = make_fake('FakeUInt')
    fake_template = {
        dt: make_fake(f'Fake_{dt}')
        for dt in ['float32', 'float64', 'int8', 'int16', 'int32', 'intc',
                   'int64', 'longlong', 'uint8', 'uint16', 'uint32', 'uintc',
                   'uint64', 'ulonglong', 'char']
    }
    # Alias the pythonic names to the sized instantiations, as on Windows
    # where 'int32', 'int' both resolve to the C long instantiation.
    fake_template['int32'] = shared_int
    fake_template['int'] = shared_int
    fake_template['uint32'] = shared_uint
    fake_template['uint'] = shared_uint

    register_template_overrides(FakeMixin, fake_template, 'Fake')

    check(len(calls) == 15,
          f"expected 15 override calls (17 dtype strings, 2 aliased), got {len(calls)}")
    overridden = {}
    for base, sub in calls:
        check(base not in overridden,
              f"{base.__name__} overridden more than once")
        overridden[base] = sub
    check(overridden[shared_int].__name__ == 'Fake_int32',
          f"aliased int override should keep sized name Fake_int32, "
          f"got {overridden[shared_int].__name__}")
    check(overridden[shared_uint].__name__ == 'Fake_uint32',
          f"aliased uint override should keep sized name Fake_uint32, "
          f"got {overridden[shared_uint].__name__}")
    print("  test_template_override_dedup PASSED")

test_template_override_dedup()


# -------------------------------------------------------------------
# 2c. Template access — dtype instance agrees with scalar type
# -------------------------------------------------------------------
def test_template_dtype_matches_scalar():
    from vtkmodules.vtkCommonCore import vtkAOSDataArrayTemplate

    # Indexing a template by the numpy scalar type and by the equivalent
    # numpy.dtype instance must resolve to the same instantiation. This
    # matters most for the sized types that numpy binds to C 'long' first
    # (int64/uint64 on LP64, int32/uint32 on LLP64), where the scalar type
    # name and the dtype's underlying C type would otherwise disagree.
    for dt in [np.int8, np.uint8, np.int16, np.uint16, np.int32, np.uint32,
               np.int64, np.uint64, np.intc, np.uintc, np.longlong,
               np.ulonglong, np.float32, np.float64]:
        by_type = vtkAOSDataArrayTemplate[dt]
        by_dtype = vtkAOSDataArrayTemplate[np.dtype(dt)]
        check(by_type is by_dtype,
              f"vtkAOSDataArrayTemplate[{dt.__name__}] ({by_type}) and "
              f"[np.dtype('{np.dtype(dt).name}')] ({by_dtype}) should be the "
              f"same instantiation")
    print("  test_template_dtype_matches_scalar PASSED")

test_template_dtype_matches_scalar()


# -------------------------------------------------------------------
# 3. Properties — shape, dtype, ndim, size
# -------------------------------------------------------------------
def test_properties():
    vtk_arr, data = make_aos(5, 3)
    check(vtk_arr.shape == (5, 3), f"shape should be (5, 3), got {vtk_arr.shape}")
    check(vtk_arr.ndim == 2, f"ndim should be 2, got {vtk_arr.ndim}")
    check(vtk_arr.size == 15, f"size should be 15, got {vtk_arr.size}")
    check(vtk_arr.dtype == np.float64, f"dtype should be float64, got {vtk_arr.dtype}")

    vtk_arr1, data1 = make_aos_1comp(10)
    check(vtk_arr1.shape == (10,), f"1-comp shape should be (10,), got {vtk_arr1.shape}")
    check(vtk_arr1.ndim == 1, f"1-comp ndim should be 1, got {vtk_arr1.ndim}")
    check(vtk_arr1.size == 10, f"1-comp size should be 10, got {vtk_arr1.size}")
    print("  test_properties PASSED")

test_properties()


# -------------------------------------------------------------------
# 4. __array__ — correctness and zero-copy
# -------------------------------------------------------------------
def test_array_protocol():
    vtk_arr, data = make_aos(5, 3)
    arr = np.array(vtk_arr)
    check(np.array_equal(arr, data), "__array__ data mismatch")

    # Check that np.asarray returns a view (zero-copy)
    view = np.asarray(vtk_arr)
    check(np.array_equal(view, data), "np.asarray data mismatch")
    print("  test_array_protocol PASSED")

test_array_protocol()


# -------------------------------------------------------------------
# 5. Zero-copy — mutations visible both directions
# -------------------------------------------------------------------
def test_zero_copy():
    vtk_arr, data = make_aos(5, 3)
    view = vtk_arr._array_view
    check(view is not None, "array view should not be None")

    # Modify through numpy view
    old_val = view[2, 1]
    view[2, 1] = 999.0
    check(vtk_arr.GetComponent(2, 1) == 999.0,
          f"VTK should see numpy modification, got {vtk_arr.GetComponent(2, 1)}")

    # Modify through VTK
    vtk_arr.SetComponent(0, 0, -42.0)
    check(view[0, 0] == -42.0,
          f"numpy should see VTK modification, got {view[0, 0]}")
    print("  test_zero_copy PASSED")

test_zero_copy()


# -------------------------------------------------------------------
# 6. Arithmetic — scalar ops, array+array, broadcasting
# -------------------------------------------------------------------
def test_arithmetic():
    vtk_arr, data = make_aos(5, 3)

    # scalar
    result = vtk_arr + 1
    check(np.array_equal(result, data + 1), "scalar add failed")
    result = vtk_arr * 2
    check(np.array_equal(result, data * 2), "scalar mul failed")
    result = vtk_arr - 1
    check(np.array_equal(result, data - 1), "scalar sub failed")
    result = vtk_arr / 2
    check(np.allclose(result, data / 2), "scalar div failed")

    # array + array
    vtk_arr2, data2 = make_aos(5, 3)
    result = vtk_arr + vtk_arr2
    check(np.array_equal(result, data + data2), "array+array failed")

    # broadcasting (n,3) + (n,)  — reshape_for_broadcast adds trailing dim
    vtk_1d, data_1d = make_aos_1comp(5)
    result = vtk_arr + vtk_1d
    expected = data + data_1d.reshape(-1, 1)
    check(np.array_equal(result, expected),
          f"broadcast (n,3)+(n,) failed: {result} vs {expected}")

    # reverse ops
    result = 10 - vtk_arr
    check(np.array_equal(result, 10 - data), "rsub failed")
    result = 2 * vtk_arr
    check(np.array_equal(result, 2 * data), "rmul failed")

    print("  test_arithmetic PASSED")

test_arithmetic()


# -------------------------------------------------------------------
# 7. Comparison operators
# -------------------------------------------------------------------
def test_comparison():
    vtk_arr, data = make_aos(5, 3)
    check(np.array_equal(vtk_arr > 5, data > 5), "__gt__ failed")
    check(np.array_equal(vtk_arr < 5, data < 5), "__lt__ failed")
    check(np.array_equal(vtk_arr >= 5, data >= 5), "__ge__ failed")
    check(np.array_equal(vtk_arr <= 5, data <= 5), "__le__ failed")
    check(np.array_equal(vtk_arr == 5, data == 5), "__eq__ failed")
    check(np.array_equal(vtk_arr != 5, data != 5), "__ne__ failed")
    print("  test_comparison PASSED")

test_comparison()


# -------------------------------------------------------------------
# 8. Ufuncs — np.sin, np.sqrt, np.add
# -------------------------------------------------------------------
def test_ufuncs():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)
    # Offset data to avoid sqrt of 0 issues
    data_shifted = data + 1.0

    vtk_shifted = numpy_to_vtk(data_shifted)
    check(np.allclose(np.sin(vtk_shifted), np.sin(data_shifted)), "np.sin failed")
    check(np.allclose(np.sqrt(vtk_shifted), np.sqrt(data_shifted)), "np.sqrt failed")

    vtk_arr2, data2 = make_aos(5, 3, dtype=np.float64)
    result = np.add(vtk_arr, vtk_arr2)
    check(np.array_equal(result, np.add(data, data2)), "np.add failed")
    print("  test_ufuncs PASSED")

test_ufuncs()


# -------------------------------------------------------------------
# 9. Indexing — element, slice, column, fancy, boolean
# -------------------------------------------------------------------
def test_indexing():
    vtk_arr, data = make_aos(5, 3)

    # Element
    check(np.array_equal(vtk_arr[0], data[0]), "element index failed")
    check(np.array_equal(vtk_arr[-1], data[-1]), "negative element index failed")

    # Slice
    check(np.array_equal(vtk_arr[1:3], data[1:3]), "slice failed")

    # Column
    check(np.array_equal(vtk_arr[:, 0], data[:, 0]), "column index failed")
    check(np.array_equal(vtk_arr[:, -1], data[:, -1]), "negative column index failed")

    # Fancy indexing
    idx = [0, 2, 4]
    check(np.array_equal(vtk_arr[idx], data[idx]), "fancy index failed")

    # Boolean indexing
    mask = np.array([True, False, True, False, True])
    check(np.array_equal(vtk_arr[mask], data[mask]), "boolean index failed")

    # 1-component indexing
    vtk_1d, data_1d = make_aos_1comp(10)
    check(vtk_1d[3] == data_1d[3], "1-comp element index failed")
    check(np.array_equal(vtk_1d[2:5], data_1d[2:5]), "1-comp slice failed")

    print("  test_indexing PASSED")

test_indexing()


# -------------------------------------------------------------------
# 10. Setitem — element, slice, column
# -------------------------------------------------------------------
def test_setitem():
    vtk_arr, data = make_aos(5, 3)

    vtk_arr[0] = [100, 200, 300]
    check(vtk_arr.GetComponent(0, 0) == 100, "setitem element comp 0 failed")
    check(vtk_arr.GetComponent(0, 1) == 200, "setitem element comp 1 failed")
    check(vtk_arr.GetComponent(0, 2) == 300, "setitem element comp 2 failed")

    vtk_arr[1:3] = 42
    view = vtk_arr._array_view
    check(view[1, 0] == 42 and view[2, 2] == 42, "setitem slice failed")

    vtk_arr[:, 0] = -1
    check(view[0, 0] == -1 and view[4, 0] == -1, "setitem column failed")

    print("  test_setitem PASSED")

test_setitem()


# -------------------------------------------------------------------
# 11. Reductions — sum, mean, min, max with axis
# -------------------------------------------------------------------
def test_reductions():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)

    check(np.isclose(vtk_arr.sum(), data.sum()), f"sum() failed: {vtk_arr.sum()} vs {data.sum()}")
    check(np.allclose(vtk_arr.sum(axis=0), data.sum(axis=0)), "sum(axis=0) failed")
    check(np.allclose(vtk_arr.sum(axis=1), data.sum(axis=1)), "sum(axis=1) failed")

    check(np.isclose(vtk_arr.mean(), data.mean()), "mean() failed")
    check(np.allclose(vtk_arr.mean(axis=0), data.mean(axis=0)), "mean(axis=0) failed")

    check(vtk_arr.min() == data.min(), "min() failed")
    check(np.array_equal(vtk_arr.min(axis=0), data.min(axis=0)), "min(axis=0) failed")

    check(vtk_arr.max() == data.max(), "max() failed")
    check(np.array_equal(vtk_arr.max(axis=0), data.max(axis=0)), "max(axis=0) failed")

    print("  test_reductions PASSED")

test_reductions()


# -------------------------------------------------------------------
# 12. Memory safety — BufferChangedEvent invalidates cache
# -------------------------------------------------------------------
def test_memory_safety():
    from vtkmodules.numpy_interface.vtk_aos_array import _UNINITIALIZED

    vtk_arr = vtkFloatArray()
    vtk_arr.SetNumberOfComponents(3)
    vtk_arr.SetNumberOfTuples(5)
    for i in range(5):
        for c in range(3):
            vtk_arr.SetComponent(i, c, float(i * 3 + c))

    # Force cache init
    view1 = vtk_arr._array_view
    check(view1 is not None, "initial view should not be None")
    check(view1.shape == (5, 3), f"initial shape should be (5, 3), got {view1.shape}")

    # ReserveTuples to much larger (triggers BufferChangedEvent via ReallocateTuples)
    vtk_arr.ReserveTuples(1000)
    vtk_arr.SetNumberOfTuples(1000)

    # Cache should be invalidated
    check(vtk_arr._array_cache is _UNINITIALIZED,
          "cache should be UNINITIALIZED after resize")

    # New view should work with new size
    for i in range(1000):
        for c in range(3):
            vtk_arr.SetComponent(i, c, float(i * 3 + c))
    view2 = vtk_arr._array_view
    check(view2 is not None, "new view should not be None after resize")
    check(view2.shape == (1000, 3), f"new view shape should be (1000, 3), got {view2.shape}")
    check(view2[999, 2] == 2999.0, f"new view data should be correct, got {view2[999, 2]}")

    print("  test_memory_safety PASSED")

test_memory_safety()


# -------------------------------------------------------------------
# 13. Metadata — _dataset, _association via data_model
# -------------------------------------------------------------------
def test_metadata():
    from vtkmodules.vtkCommonDataModel import vtkPolyData, vtkDataObject

    pd = vtkPolyData()
    pd.GetPointData().SetNumberOfTuples(5)

    vtk_arr, data = make_aos(5, 3)
    vtk_arr.SetName("coords")
    pd.GetPointData().AddArray(vtk_arr)

    # Access through data_model
    arr = pd.point_data["coords"]
    check(isinstance(arr, VTKAOSArray), f"Should get VTKAOSArray from data_model, got {type(arr).__name__}")
    check(arr._association == vtkDataObject.POINT,
          f"association should be POINT, got {arr._association}")
    check(arr._dataset is not None, "_dataset should be set")

    print("  test_metadata PASSED")

test_metadata()


# -------------------------------------------------------------------
# 14. _from_array — round-trip numpy→VTK→numpy
# -------------------------------------------------------------------
def test_from_array():
    data = np.array([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], dtype=np.float64)
    vtk_arr = VTKAOSArray._from_array(data)
    check(isinstance(vtk_arr, VTKAOSArray),
          f"_from_array should return VTKAOSArray, got {type(vtk_arr).__name__}")
    result = np.array(vtk_arr)
    check(np.array_equal(result, data), "_from_array round-trip failed")
    print("  test_from_array PASSED")

test_from_array()


# -------------------------------------------------------------------
# 15. Multiple dtypes — float32, float64, int32, int64
# -------------------------------------------------------------------
def test_dtypes():
    for dtype in [np.float32, np.float64, np.int32, np.int64]:
        vtk_arr, data = make_aos(5, 3, dtype=dtype)
        result = np.array(vtk_arr)
        check(result.dtype == dtype, f"dtype mismatch for {dtype}: got {result.dtype}")
        check(np.array_equal(result, data), f"data mismatch for {dtype}")
    print("  test_dtypes PASSED")

test_dtypes()


# -------------------------------------------------------------------
# 16. Empty arrays — 0 tuples, populate later
# -------------------------------------------------------------------
def test_empty():
    a = vtkFloatArray()
    a.SetNumberOfComponents(3)
    check(isinstance(a, VTKAOSArray), "empty array should be VTKAOSArray")
    check(a.shape == (0, 3), f"empty shape should be (0, 3), got {a.shape}")
    check(len(a) == 0, "empty len should be 0")

    arr = np.array(a)
    check(arr.shape == (0, 3), f"empty np.array shape should be (0, 3), got {arr.shape}")

    # Populate later
    a.SetNumberOfTuples(3)
    for i in range(3):
        for c in range(3):
            a.SetComponent(i, c, float(i * 3 + c))

    view = a._array_view
    check(view is not None, "view should work after populating empty array")
    check(view.shape == (3, 3), f"shape should be (3, 3) after populate, got {view.shape}")
    check(view[2, 2] == 8.0, f"data should be correct after populate, got {view[2, 2]}")
    print("  test_empty PASSED")

test_empty()


# -------------------------------------------------------------------
# 17. VTK method access — GetName, SetName, GetNumberOfTuples
# -------------------------------------------------------------------
def test_vtk_methods():
    vtk_arr, data = make_aos(5, 3)
    vtk_arr.SetName("my_array")
    check(vtk_arr.GetName() == "my_array", f"GetName failed: {vtk_arr.GetName()}")
    check(vtk_arr.GetNumberOfTuples() == 5,
          f"GetNumberOfTuples failed: {vtk_arr.GetNumberOfTuples()}")
    check(vtk_arr.GetNumberOfComponents() == 3,
          f"GetNumberOfComponents failed: {vtk_arr.GetNumberOfComponents()}")
    print("  test_vtk_methods PASSED")

test_vtk_methods()


# -------------------------------------------------------------------
# 18. Unary operators
# -------------------------------------------------------------------
def test_unary():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)
    check(np.array_equal(-vtk_arr, -data), "__neg__ failed")
    check(np.array_equal(abs(vtk_arr), np.abs(data)), "__abs__ failed")
    print("  test_unary PASSED")

test_unary()


# -------------------------------------------------------------------
# 19. Shape / layout methods
# -------------------------------------------------------------------
def test_shape_methods():
    vtk_arr, data = make_aos(5, 3)
    check(np.array_equal(vtk_arr.flatten(), data.flatten()), "flatten failed")
    check(np.array_equal(vtk_arr.ravel(), data.ravel()), "ravel failed")
    check(np.array_equal(vtk_arr.reshape(15), data.reshape(15)), "reshape failed")
    check(vtk_arr.tolist() == data.tolist(), "tolist failed")
    check(np.array_equal(vtk_arr.T, data.T), "T failed")
    print("  test_shape_methods PASSED")

test_shape_methods()


# -------------------------------------------------------------------
# 20. __len__, __iter__, __repr__, __str__
# -------------------------------------------------------------------
def test_utils():
    vtk_arr, data = make_aos(5, 3)
    check(len(vtk_arr) == 5, f"__len__ failed: {len(vtk_arr)}")

    items = list(vtk_arr)
    check(len(items) == 5, f"__iter__ length failed: {len(items)}")
    check(np.array_equal(items[0], data[0]), "__iter__ data failed")

    r = repr(vtk_arr)
    check("VTKAOSArray" in r, f"__repr__ should contain VTKAOSArray: {r}")

    s = str(vtk_arr)
    check(len(s) > 0, "__str__ should not be empty")
    print("  test_utils PASSED")

test_utils()


# -------------------------------------------------------------------
# 21. data_model access returns VTKAOSArray
# -------------------------------------------------------------------
def test_data_model_access():
    from vtkmodules.vtkCommonDataModel import vtkPolyData

    pd = vtkPolyData()
    pd.GetPointData().SetNumberOfTuples(5)

    vtk_arr = vtkFloatArray()
    vtk_arr.SetName("test_dm")
    vtk_arr.SetNumberOfComponents(3)
    vtk_arr.SetNumberOfTuples(5)
    for i in range(15):
        vtk_arr.SetComponent(i // 3, i % 3, float(i))
    pd.GetPointData().AddArray(vtk_arr)

    # Access via data_model returns VTKAOSArray directly
    arr = pd.point_data["test_dm"]
    check(isinstance(arr, VTKAOSArray),
          f"data_model access should return VTKAOSArray, got {type(arr).__name__}")
    check(np.array_equal(np.array(arr), np.arange(15, dtype=np.float32).reshape(5, 3)),
          "data_model access data mismatch")
    print("  test_data_model_access PASSED")

test_data_model_access()


# -------------------------------------------------------------------
# 22. astype
# -------------------------------------------------------------------
def test_astype():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)
    result = vtk_arr.astype(np.float32)
    check(result.dtype == np.float32, f"astype dtype should be float32, got {result.dtype}")
    check(np.allclose(result, data.astype(np.float32)), "astype data mismatch")
    print("  test_astype PASSED")

test_astype()


# -------------------------------------------------------------------
# 23. clip and round
# -------------------------------------------------------------------
def test_clip_round():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)
    clipped = vtk_arr.clip(2.0, 10.0)
    check(np.array_equal(clipped, data.clip(2.0, 10.0)), "clip failed")

    rounded = vtk_arr.round(0)
    check(np.array_equal(rounded, data.round(0)), "round failed")
    print("  test_clip_round PASSED")

test_clip_round()


# -------------------------------------------------------------------
# 24. nbytes
# -------------------------------------------------------------------
def test_nbytes():
    vtk_arr, data = make_aos(5, 3, dtype=np.float64)
    check(vtk_arr.nbytes == data.nbytes, f"nbytes mismatch: {vtk_arr.nbytes} vs {data.nbytes}")
    print("  test_nbytes PASSED")

test_nbytes()


# -------------------------------------------------------------------
# 25. Metadata propagation through element-wise operations
# -------------------------------------------------------------------
def test_metadata_propagation():
    from vtkmodules.vtkCommonDataModel import vtkPolyData, vtkDataObject

    pd = vtkPolyData()
    pd.GetPointData().SetNumberOfTuples(5)

    vtk_arr, data = make_aos(5, 3)
    vtk_arr.SetName("coords")
    pd.GetPointData().AddArray(vtk_arr)

    arr = pd.point_data["coords"]
    check(arr._dataset is not None, "metadata_propagation: _dataset should be set")
    check(arr._association == vtkDataObject.POINT,
          "metadata_propagation: _association should be POINT")

    # Arithmetic: arr + 1
    result = arr + 1
    check(isinstance(result, VTKAOSArray),
          f"arr+1 should be VTKAOSArray, got {type(result).__name__}")
    check(result.dataset is not None, "arr+1 should have DataSet")
    check(result.association == vtkDataObject.POINT, "arr+1 should have Association")

    # Ufunc: np.sin(arr)
    result = np.sin(arr)
    check(isinstance(result, VTKAOSArray),
          f"np.sin(arr) should be VTKAOSArray, got {type(result).__name__}")
    check(result.dataset is not None, "np.sin(arr) should have DataSet")
    check(result.association == vtkDataObject.POINT, "np.sin(arr) should have Association")

    # Unary: -arr
    result = -arr
    check(isinstance(result, VTKAOSArray),
          f"-arr should be VTKAOSArray, got {type(result).__name__}")
    check(result.dataset is not None, "-arr should have DataSet")
    check(result.association == vtkDataObject.POINT, "-arr should have Association")

    # Unary: abs(arr)
    result = abs(arr)
    check(isinstance(result, VTKAOSArray),
          f"abs(arr) should be VTKAOSArray, got {type(result).__name__}")
    check(result.dataset is not None, "abs(arr) should have DataSet")
    check(result.association == vtkDataObject.POINT, "abs(arr) should have Association")

    # Comparison: arr > 0 gives a numpy bool array (a mask).
    result = arr > 0
    check(type(result) is np.ndarray and result.dtype == np.bool_,
          f"arr>0 should be a numpy bool array, got {type(result).__name__}")

    # Reductions should NOT return VTKAOSArray
    result = arr.sum()
    check(not isinstance(result, VTKAOSArray),
          "arr.sum() should be plain scalar, not VTKAOSArray")

    result = arr.sum(axis=0)
    check(not isinstance(result, VTKAOSArray),
          "arr.sum(axis=0) should be plain ndarray, not VTKAOSArray")

    print("  test_metadata_propagation PASSED")

test_metadata_propagation()


# -------------------------------------------------------------------
# 14. No reference cycle — array and vtkBuffer must be collectable
# -------------------------------------------------------------------
def test_no_leak():
    import gc

    from vtkmodules.vtkCommonCore import vtkObjectBase

    gc.collect()
    before = {id(o) for o in gc.get_objects() if isinstance(o, vtkObjectBase)}

    arr = vtkDoubleArray()
    arr.InsertNextValue(0)
    # Take an element — exercises __array__ and populates _array_cache
    _ = arr[0]

    del arr
    gc.collect()

    leaked = [o for o in gc.get_objects()
              if isinstance(o, vtkObjectBase) and id(o) not in before]
    check(leaked == [],
          f"VTKAOSArray must not leak after GC; leaked: "
          f"{[o.__class__.__name__ for o in leaked]}")

    print("  test_no_leak PASSED")

test_no_leak()


# -------------------------------------------------------------------
# Views handed out are separate ndarrays
# -------------------------------------------------------------------
def test_views_are_separate():
    # Changing the flags of a view must not change the array's own.
    arr = vtkDoubleArray()
    arr.SetNumberOfTuples(3)
    arr.to_numpy().setflags(write=False)
    np.asarray(arr.to_numpy())
    try:
        arr[0] = 25
    except ValueError as e:
        check(False, f"arr[0] = 25 after a view was made read-only: {e}")
    check(arr[0] == 25, f"arr[0] is {arr[0]}")

    print("  test_views_are_separate PASSED")

test_views_are_separate()


# -------------------------------------------------------------------
# The cached view follows the number of tuples
# -------------------------------------------------------------------
def test_view_follows_size():
    # Inserting into reserved space doesn't reallocate, so there is no
    # BufferChangedEvent; the view must still grow.
    arr = vtkDoubleArray()
    for v in range(5):
        arr.InsertNextValue(v)
    arr.ReserveTuples(100)
    check(arr.sum() == 10, f"sum before the insert is {arr.sum()}")
    arr.InsertNextValue(5)
    check(arr.sum() == 15, f"sum after an insert into reserved space is {arr.sum()}")
    check((arr + 0).shape == (6,), f"(arr + 0).shape is {(arr + 0).shape}")
    check(arr[5] == 5, f"arr[5] is {arr[5]}")
    arr.SetNumberOfTuples(3)
    check(arr.sum() == 3, f"sum after shrinking is {arr.sum()}")

    # A view made before the view was refreshed still gets the warning
    # when the array reallocates.
    import warnings
    arr = vtkDoubleArray()
    arr.ReserveTuples(10)
    arr.SetNumberOfTuples(3)
    view = arr.to_numpy()
    arr.InsertNextValue(1.0)
    arr.sum()
    with warnings.catch_warnings(record=True) as caught:
        warnings.simplefilter("always")
        arr.ReserveTuples(100000)
    check(any(issubclass(w.category, RuntimeWarning) for w in caught),
          "no reallocation warning for a view made before a refresh")
    del view

    print("  test_view_follows_size PASSED")

test_view_follows_size()


# -------------------------------------------------------------------
# Views of memory a numpy array owns stay valid when VTK reallocates
# -------------------------------------------------------------------
def test_numpy_owned_memory_no_warning():
    import warnings

    def warned(arr, tuples):
        view = arr.to_numpy()  # noqa: F841 (holds the view)
        with warnings.catch_warnings(record=True) as caught:
            warnings.simplefilter("always")
            arr.ReserveTuples(tuples)
        return any(issubclass(w.category, RuntimeWarning) for w in caught)

    owner = np.arange(5.0)
    arr = numpy_to_vtk(owner)
    check(not warned(arr, 100000), "warning for a view of memory that a numpy array owns")
    # After the reallocation, the memory is VTK's.
    check(warned(arr, 1000000), "no warning for a view of VTK's memory after a reallocation")

    print("  test_numpy_owned_memory_no_warning PASSED")

test_numpy_owned_memory_no_warning()

# vtkCharArray
# -------------------------------------------------------------------
def test_char_array():
    """vtkCharArray (C char) gets the mixin too. numpy has no dtype for C
    char, so its values are int8, as with vtk_to_numpy()."""
    from vtkmodules.vtkCommonCore import vtkCharArray, vtkSOADataArrayTemplate
    # C char is unsigned on some platforms (Linux on ARM), so use values
    # that are the same signed and unsigned.
    values = np.array([5, 0, 7, 65], dtype=np.int8)
    for cls, mixin in ((vtkCharArray, VTKAOSArray),
                       (vtkSOADataArrayTemplate["char"], VTKSOAArray)):
        name = cls.__name__
        arr = cls()
        arr.SetNumberOfTuples(len(values))
        for i, v in enumerate(values):
            arr.SetTuple1(i, int(v))
        check(isinstance(arr, mixin), f"{name} is not a {mixin.__name__}")
        check(arr.dtype == np.int8, f"{name} dtype is {arr.dtype}")
        check(arr.sum() == values.sum(), f"{name} sum is {arr.sum()}")
        check(np.array_equal(arr * 2, values * 2), f"{name} * 2 mismatch")
        check(np.array_equal(arr[arr > 0], values[values > 0]),
              f"{name} masked selection mismatch")
        check(np.array_equal(vtk_to_numpy(arr), values),
              f"vtk_to_numpy({name}) mismatch")
    print("  test_char_array PASSED")

test_char_array()


# -------------------------------------------------------------------
# Done
# -------------------------------------------------------------------
if errors:
    print(f"\n{errors} error(s) found!")
    sys.exit(1)
else:
    print("\nAll tests passed!")
