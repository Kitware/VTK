"""Shared base mixin and utilities for VTK data array Python wrappers.

Provides:
- ``VTKDataArrayMixin`` — base class with metadata management, shape properties,
  reduction method stubs, and shape/layout methods shared across the VTK
  array mixins (AOS, SOA).
- ``make_override_registry()`` — create an ``__array_function__`` override dict
  and decorator pair.
- ``register_template_overrides()`` — register a mixin as override for all
  dtype instantiations of a VTK template class.
"""
import numpy

from ..util import numpy_support

# Given when a VTK array reallocates while numpy views of its old memory
# are still in use.
STALE_VIEW_WARNING = (
    "The underlying VTK array has reallocated its buffer. "
    "Any numpy view previously obtained from this array is "
    "now stale and points to invalid memory. Please "
    "retrieve a fresh view from the array.")


def numpy_owns(view, owner):
    """Whether view starts in the memory of owner, a numpy array given to VTK.

    VTK does not free memory it was given, so views of it stay valid when
    VTK reallocates.
    """
    if owner is None:
        return False
    owner = numpy.asarray(owner)
    return (owner.size > 0 and view.__array_interface__['data'][0]
            == owner.__array_interface__['data'][0])


def root_array(array):
    """The ndarray at the end of array's chain of bases.

    numpy points every view of array at it (or at array itself), so it
    stays alive as long as any of them is in use.
    """
    while isinstance(array.base, numpy.ndarray):
        array = array.base
    return array


def _wrap_ndarray(result, dataset_ref=None, association=None):
    """Wrap an ndarray as an AOS array that carries the given metadata.

    A bool result (a mask) stays a numpy array: VTK has no bool array.
    """
    if result.ndim > 2 or result.dtype == numpy.bool_:
        # VTK arrays have tuples and components only, and masks are numpy
        # bool arrays.
        return result
    vtk_arr = numpy_support.numpy_to_vtk(result)
    vtk_arr._dataset = dataset_ref
    vtk_arr._association = association
    return vtk_arr


class VTKDataArrayMixin:
    """Shared base for VTK data array Python mixins (AOS, SOA).

    Subclasses must provide ``__array__()``, ``GetNumberOfTuples()``,
    ``GetNumberOfComponents()``, and ``GetDataType()`` (inherited from the
    VTK base class in the MRO).
    """

    # Class-level defaults so the properties work even if __init__ is skipped
    # (SWIG pointer reconstruction takes an early return).
    _dataset = None
    _association = None

    # ---- metadata management ------------------------------------------------
    def _set_dataset(self, dataset):
        """Store a weak reference to the owning dataset.

        The reference must stay weak: this is a child-to-parent back
        reference, and a strong one would be pinned in vtkPythonUtil's ghost
        map once this wrapper is released, leaking the whole dataset.
        """
        if dataset is None:
            self._dataset = None
            return
        # Reuse the existing holder -- get_array() re-sets the owner on every
        # point_data/cell_data lookup, which is a hot path.
        ref = self._dataset
        if ref is None:
            from ..vtkCommonCore import vtkWeakReference
            ref = vtkWeakReference()
            self._dataset = ref
        ref.Set(dataset)

    @property
    def dataset(self):
        """Return the owning dataset (dereferenced from weak ref)."""
        if self._dataset is not None:
            return self._dataset.Get()
        return None

    @dataset.setter
    def dataset(self, value):
        self._set_dataset(value)

    @property
    def association(self):
        """Return the association type (POINT, CELL, etc.)."""
        return self._association

    @association.setter
    def association(self, value):
        self._association = value

    # ---- _wrap_result (AOS — NOT SOA) ----------------------------------------
    def _wrap_result(self, result):
        """Wrap a numpy result as VTKAOSArray preserving metadata.

        Only wraps if result is an ndarray with same number of tuples.
        Returns plain ndarray/scalar otherwise. The results of ufuncs with
        more than one output, such as ``divmod``, are wrapped one by one.
        """
        if isinstance(result, tuple):
            return tuple(self._wrap_result(r) for r in result)
        if not isinstance(result, numpy.ndarray) or result.ndim == 0:
            return result
        if result.shape[0] != self.GetNumberOfTuples():
            return result
        return _wrap_ndarray(result, self._dataset, self._association)

    # ---- shape properties ---------------------------------------------------
    @property
    def shape(self):
        nc = self.GetNumberOfComponents()
        nt = self.GetNumberOfTuples()
        return (nt,) if nc == 1 else (nt, nc)

    @property
    def ndim(self):
        return len(self.shape)

    @property
    def size(self):
        return self.GetNumberOfTuples() * self.GetNumberOfComponents()

    @property
    def T(self):
        return self.__array__().T

    # ---- DLPack -------------------------------------------------------------
    # An array that is one buffer of a DLPack data type (an AOS array, a
    # single-component SOA array, a device array) speaks DLPack itself, so
    # torch.from_dlpack(array) and numpy.from_dlpack(array) give a view
    # without a copy, on the host or on a GPU. Other arrays (implicit ones,
    # SOA arrays of several components) have no __dlpack__ at all, rather
    # than one that raises: torch.asarray(), torch.as_tensor() and
    # torch.tensor() call __dlpack__ whenever it exists, and use __array__
    # only when it doesn't.
    @property
    def __dlpack__(self):
        self._dlpack_check('__dlpack__')
        return self._dlpack

    @property
    def __dlpack_device__(self):
        self._dlpack_check('__dlpack_device__')
        return self._dlpack_device

    def _dlpack_check(self, attribute):
        from ..util import dlpack_support
        try:
            dlpack_support._exportable(self)
        except (TypeError, ValueError) as e:
            raise AttributeError(
                f"'{type(self).__name__}' object has no attribute '{attribute}': {e}"
            ) from None

    def _dlpack(self, *, stream=None, max_version=None, dl_device=None, copy=None):
        """Export the array as a DLPack capsule, a view of its memory with
        the array's shape. *stream* is ignored, see dlpack_support."""
        from ..util import dlpack_support
        if copy is True:
            raise BufferError("a VTK array exports a view of its memory; it cannot copy")
        if dl_device is not None and tuple(dl_device) != self._dlpack_device():
            raise BufferError(
                f"the array is on device {self._dlpack_device()}, not {tuple(dl_device)}")
        versioned = max_version is not None and max_version[0] >= 1
        return dlpack_support._vtk_to_dlpack(self, None, versioned, ndim=self.ndim)

    def _dlpack_device(self):
        """The DLPack device type and number of the array's memory."""
        from ..util import dlpack_support
        return dlpack_support.DLPackArray(self).__dlpack_device__()

    # ---- hash (needed since all mixins define __eq__) -----------------------
    __hash__ = None

    # ---- __len__ / __bool__ -------------------------------------------------
    def __len__(self):
        return self.GetNumberOfTuples()

    def __bool__(self):
        # VTK objects are always truthy.  Without this, Python falls back to
        # __len__ and treats empty arrays as falsy, breaking code that uses
        # ``if array:`` to test for a non-None reference.
        return True

    # ---- bitwise operators and divmod ----------------------------------------
    # These go through the ufuncs, so each array type's __array_ufunc__
    # decides the result. On bool values, they are logical, as in numpy.
    def __and__(self, other):       return numpy.bitwise_and(self, other)
    def __rand__(self, other):      return numpy.bitwise_and(other, self)
    def __or__(self, other):        return numpy.bitwise_or(self, other)
    def __ror__(self, other):       return numpy.bitwise_or(other, self)
    def __xor__(self, other):       return numpy.bitwise_xor(self, other)
    def __rxor__(self, other):      return numpy.bitwise_xor(other, self)
    def __invert__(self):           return numpy.invert(self)
    def __divmod__(self, other):    return numpy.divmod(self, other)
    def __rdivmod__(self, other):   return numpy.divmod(other, self)

    # ---- reduction methods (delegate to numpy free functions) ----------------
    def sum(self, axis=None, **kwargs):
        return numpy.sum(self, axis=axis, **kwargs)

    def mean(self, axis=None, **kwargs):
        return numpy.mean(self, axis=axis, **kwargs)

    def min(self, axis=None, **kwargs):
        return numpy.min(self, axis=axis, **kwargs)

    def max(self, axis=None, **kwargs):
        return numpy.max(self, axis=axis, **kwargs)

    def std(self, axis=None, **kwargs):
        return numpy.std(self, axis=axis, **kwargs)

    def var(self, axis=None, **kwargs):
        return numpy.var(self, axis=axis, **kwargs)

    def any(self, axis=None, **kwargs):
        return numpy.any(self, axis=axis, **kwargs)

    def all(self, axis=None, **kwargs):
        return numpy.all(self, axis=axis, **kwargs)

    def prod(self, axis=None, **kwargs):
        return numpy.prod(self, axis=axis, **kwargs)

    def argmin(self, axis=None, **kwargs):
        return numpy.argmin(self, axis=axis, **kwargs)

    def argmax(self, axis=None, **kwargs):
        return numpy.argmax(self, axis=axis, **kwargs)

    def cumsum(self, axis=None, **kwargs):
        return numpy.cumsum(self, axis=axis, **kwargs)

    def cumprod(self, axis=None, **kwargs):
        return numpy.cumprod(self, axis=axis, **kwargs)

    def nonzero(self):
        return numpy.nonzero(self)

    # ---- shape / layout methods (materialize via __array__) -----------------
    def reshape(self, *args, **kwargs):
        return self.__array__().reshape(*args, **kwargs)

    def flatten(self, order='C'):
        return self.__array__().flatten(order=order)

    def ravel(self, order='C'):
        return self.__array__().ravel(order=order)

    def copy(self, order='C'):
        return self.__array__().copy(order=order)

    def squeeze(self, axis=None):
        return self.__array__().squeeze(axis=axis)

    def transpose(self, *axes):
        return self.__array__().transpose(*axes)

    def tolist(self):
        return self.__array__().tolist()

    def clip(self, a_min=None, a_max=None, **kwargs):
        return numpy.clip(self.__array__(), a_min, a_max, **kwargs)

    def round(self, decimals=0, **kwargs):
        return numpy.round(self.__array__(), decimals=decimals, **kwargs)

    def sort(self, axis=0, **kwargs):
        return numpy.sort(self.__array__(), axis=axis, **kwargs)

    def dot(self, other):
        return numpy.dot(self, other)

    def astype(self, dtype):
        return self.__array__().astype(dtype)


def make_override_registry():
    """Create an override dict + decorator for ``__array_function__`` dispatch.

    Returns ``(registry_dict, register_decorator)``.

    Usage::

        MY_OVERRIDE, _override_mine = make_override_registry()

        @_override_mine(numpy.sum)
        def _my_sum(a, axis=None, **kw): ...
    """
    registry = {}

    def register(numpy_function):
        def decorator(func):
            registry[numpy_function] = func
            return func
        return decorator

    return registry, register


def register_template_overrides(mixin_cls, template_cls, name_prefix,
                                concrete_classes=None):
    """Register a mixin as override for all dtype instantiations of a VTK template.

    Parameters
    ----------
    mixin_cls : type
        The Python mixin class (e.g. VTKAOSArray).
    template_cls : VTK template class
        The VTK template (e.g. vtkAOSDataArrayTemplate).
    name_prefix : str
        Prefix for the generated class names (e.g. 'VTKAOSArray').
    concrete_classes : list of type, optional
        Additional concrete VTK classes to override (e.g. vtkFloatArray).
    """
    _dtype_strings = [
        'float32', 'float64',
        # Sized names precede the C-type names and pythonic aliases so the
        # dedup below keeps the sized name when several resolve to the same
        # instantiation. 'longlong'/'ulonglong' keep the C long long template
        # base covered on LP64, where numpy's int64/uint64 map to C long/ulong
        # and so no sized name would otherwise reach it; 'intc'/'uintc' do the
        # same for the C int base on LLP64/ILP32, where int32/uint32 map to
        # C long/ulong.
        'int8', 'int16', 'int32', 'intc', 'int64', 'longlong', 'int',
        'uint8', 'uint16', 'uint32', 'uintc', 'uint64', 'ulonglong', 'uint',
        # C char is a separate instantiation from signed char (int8). numpy
        # has no dtype for it, so its arrays use int8.
        'char',
    ]
    # On every platform some dtype strings resolve to the same instantiation
    # (e.g. 'int32' and 'intc' when long is 64-bit, 'int64' and 'int' too;
    # 'int32' and 'int' when long is 32-bit); override each class once,
    # keeping the sized name since sized dtypes come first in the list.
    seen = set()
    for dt in _dtype_strings:
        base = template_cls[dt]
        if id(base) in seen:
            continue
        seen.add(id(base))
        cls = type(f'{name_prefix}_{dt}', (mixin_cls, base),
                  {'__doc__': mixin_cls.__doc__})
        base.override(cls)

    if concrete_classes:
        for base in concrete_classes:
            cls = type(f'{name_prefix}_{base.__name__}', (mixin_cls, base),
                      {'__doc__': mixin_cls.__doc__})
            base.override(cls)
