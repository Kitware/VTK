"""Zero-copy exchange between VTK arrays and DLPack-speaking libraries.

DLPack is the interchange protocol used by CuPy, PyTorch, JAX, NumPy and
TensorFlow. Speaking it means a VTK array can be handed to any of them --
and taken back -- without copying, on the host or on a GPU.

    from vtkmodules.util.dlpack_support import vtk_to_dlpack, dlpack_to_vtk

    import cupy
    gpu = cupy.from_dlpack(vtk_to_dlpack(vtk_array))   # VTK -> CuPy
    back = dlpack_to_vtk(gpu)                          # CuPy -> VTK

Both directions are views. Nothing is copied, so both sides are looking at
the same memory, and a write through one is visible through the other.

A VTK array whose values are in one buffer (an AOS array, a single-component
SOA array, a device array) also speaks DLPack itself, with the array's own
shape, so the libraries take it directly:

    gpu = cupy.from_dlpack(vtk_array)
    tensor = torch.from_dlpack(vtk_array)

Lifetime
--------
That only works if the memory outlives whoever is looking at it, which is
the part these protocols exist to get right.

Exporting builds the capsule around a ``vtkMemoryDescriptor``, which holds
a reference to the source array; the reference is dropped when the
consumer releases the tensor. So a VTK array stays alive for exactly as
long as a CuPy view of it does, even if nothing else refers to it.

Importing goes the other way: the imported array holds the DLPack capsule
open, so the CuPy array behind it cannot be collected while VTK is using
it.

Neither direction requires the caller to think about this, which is the
point -- an interop layer that needs a lifetime rule written in the docs
is one that will be got wrong.

Device support
--------------
Host arrays work with plain VTK. In VTK built with Viskores, device memory
of a kind Viskores was built for is held by Viskores' arrays
(``vtkmDataArrayFactory``), so Viskores' filters run on it. Any other device
memory is held by VTK's own ``vtkDeviceDataArray`` wherever the vendor's
driver or runtime loads -- VTK needs no GPU toolkit for it, only the driver at
run time (CUDA, HIP and Level Zero). ``VTK_DLPACK_DEVICE_ARRAYS=vtk`` in the
environment prefers VTK's own arrays where both could. Without either,
importing a device tensor raises ``RuntimeError`` rather than silently copying
to the host.

Metal tensors are rejected. The data pointer a Metal tensor carries is the
``MTLBuffer`` object itself, not memory the host can read -- PyTorch's MPS
tensors, for one, are private-storage buffers with no host-readable contents
at all -- and Viskores has no Metal device adapter to hand it to instead.
Copy the tensor to the CPU first. VTK never *exports* Metal memory either,
because no VTK array can hold it.

Context, device and streams
---------------------------
Three things this module does not carry, all of them worth knowing before
relying on it for device memory.

**Context.** DLPack identifies a device with two integers, a type and an
ordinal; there is nowhere in the protocol to put a context handle. CUDA and
HIP do not need one -- the runtime keeps an implicitly shared primary
context per device, so a pointer identifies itself and every consumer lands
in the same place. Level Zero does not work that way: a USM pointer is only
meaningful inside the ``ze_context_handle_t`` it was allocated from, and
recovering that requires a context you already hold.

So for ``kDLOneAPI`` the context travels once, out of band, instead of with
every tensor. VTK has one Level Zero context per process, and
``level_zero_handles()`` reports its driver, device and context; a producer
that wants VTK to read its memory allocates *there*. The context is, in
order: one a producer gave VTK
(``vtkDeviceArrayFactory.SetLevelZeroContext(driver, device, context)``, for
a library whose context VTK cannot make, such as a SYCL runtime's default
context), else the one Viskores' SYCL queue runs in where VTK is built with
Viskores on Kokkos' SYCL backend, else one VTK makes on the first Level Zero
GPU the first time it is asked, and keeps. Give VTK a context before
importing any Level Zero tensor. On import the pointer is checked against
that context and refused if Level Zero does not know it as device or shared
memory. The check separates device memory from host memory; it cannot prove
which context a pointer came from, because drivers are not required to tell
contexts apart and Intel's does not. Exported Level Zero tensors are in that
context too. Without the Level Zero loader and a GPU (and without Viskores)
``kDLOneAPI`` tensors are refused, naming the space.

**Device ordinal.** An exported tensor's ``device_id`` is the number of the
device its memory is on, as the vendor's runtime counts devices: CUDA's and
HIP's device ordinal, or the device's index among its Level Zero driver's
devices (``vtkDeviceArrayFactory.GetDeviceOrdinal``). Where the vendor's
library cannot tell, it is 0. ``vtk_to_dlpack(array, device_id=...)`` and
``DLPackArray(array, device_id=...)`` override it.

**Streams.** ``__dlpack__`` accepts DLPack's ``stream`` argument and ignores
it. That argument is how a consumer says "make this safe to read on my
stream", so a producer with asynchronous work still queued -- Viskores on a
Kokkos backend, for instance -- can hand over memory whose contents are not
there yet, and the race has no diagnostic. Synchronize before exporting if
anything asynchronous produced the data.

The same holds for memory VTK imports and reads on the host through
``vtkDeviceDataArray``. For CUDA and HIP, VTK synchronizes the memory's
device before copying, so work the producer queued on any stream is done.
Level Zero has no device-wide synchronize, and VTK copies on a command list
of its own, so it does not wait for kernels a producer still has queued (on
a SYCL queue, for instance): synchronize the producer before VTK reads a
``kDLOneAPI`` tensor.
"""

import ctypes
import functools
import os
import sys

from vtkmodules.vtkCommonCore import (
    VTK_CHAR,
    VTK_DOUBLE,
    VTK_FLOAT,
    VTK_ID_TYPE,
    VTK_ID_TYPE_IMPL,
    VTK_INT,
    VTK_LONG,
    VTK_LONG_LONG,
    VTK_SHORT,
    VTK_SIGNED_CHAR,
    VTK_UNSIGNED_CHAR,
    VTK_UNSIGNED_INT,
    VTK_UNSIGNED_LONG,
    VTK_UNSIGNED_LONG_LONG,
    VTK_UNSIGNED_SHORT,
    vtkMemoryDescriptor,
    release_callable_address,
)

__all__ = [
    "vtk_to_dlpack",
    "dlpack_to_vtk",
    "DLPackArray",
    "supported_device_types",
    "level_zero_handles",
]

# ---------------------------------------------------------------------
# DLPack ABI
# ---------------------------------------------------------------------

kDLCPU = 1
kDLCUDA = 2
kDLCUDAHost = 3
kDLOpenCL = 4
kDLVulkan = 7
kDLMetal = 8
kDLROCM = 10
kDLROCMHost = 11
kDLCUDAManaged = 13
kDLOneAPI = 14

kDLInt = 0
kDLUInt = 1
kDLFloat = 2

# DLPack device type -> the memory-space name vtkMemoryDescriptor uses.
#
# Metal is deliberately absent. A Metal tensor's data pointer is the
# MTLBuffer object, not its contents, so reading it as host memory reads the
# object's own bytes -- PyTorch's MPS tensors come back as garbage that way,
# and they are private-storage buffers with no host-readable contents to find
# instead. dlpack_to_vtk rejects them by name.
_DEVICE_TO_SPACE = {
    kDLCPU: "host",
    kDLCUDAHost: "host",
    kDLROCMHost: "host",
    kDLCUDA: "cuda",
    kDLCUDAManaged: "cuda",
    kDLROCM: "hip",
    kDLOneAPI: "level_zero",
}

# The spaces VTK can report on export. vtkmDataArray derives its space from
# the device the data sits on, so these are the only ones that can appear.
_SPACE_TO_DEVICE = {
    "host": kDLCPU,
    "cuda": kDLCUDA,
    "hip": kDLROCM,
    "level_zero": kDLOneAPI,
}


# VTK type -> (DLPack type code, bits)
# `long` is 64-bit on LP64 (Linux, macOS) and 32-bit on LLP64 (Windows), so
# its width is asked for rather than assumed. It has to be here at all
# because numpy_to_vtk maps numpy's int64 to whichever VTK type is natively
# that size -- vtkLongArray here, vtkLongLongArray elsewhere -- so leaving it
# out breaks the round trip on exactly one class of platform.
_LONG_BITS = ctypes.sizeof(ctypes.c_long) * 8

_VTK_TO_DLPACK = {
    VTK_FLOAT: (kDLFloat, 32),
    VTK_DOUBLE: (kDLFloat, 64),
    VTK_SIGNED_CHAR: (kDLInt, 8),
    VTK_CHAR: (kDLInt, 8),
    VTK_SHORT: (kDLInt, 16),
    VTK_INT: (kDLInt, 32),
    VTK_LONG: (kDLInt, _LONG_BITS),
    VTK_LONG_LONG: (kDLInt, 64),
    VTK_UNSIGNED_CHAR: (kDLUInt, 8),
    VTK_UNSIGNED_SHORT: (kDLUInt, 16),
    VTK_UNSIGNED_INT: (kDLUInt, 32),
    VTK_UNSIGNED_LONG: (kDLUInt, _LONG_BITS),
    VTK_UNSIGNED_LONG_LONG: (kDLUInt, 64),
}
# vtkIdTypeArray reports VTK_ID_TYPE, not the integer type it stores.
_VTK_TO_DLPACK[VTK_ID_TYPE] = _VTK_TO_DLPACK[VTK_ID_TYPE_IMPL]

_DLPACK_TO_VTK = {
    (kDLFloat, 32): VTK_FLOAT,
    (kDLFloat, 64): VTK_DOUBLE,
    (kDLInt, 8): VTK_SIGNED_CHAR,
    (kDLInt, 16): VTK_SHORT,
    (kDLInt, 32): VTK_INT,
    (kDLInt, 64): VTK_LONG_LONG,
    (kDLUInt, 8): VTK_UNSIGNED_CHAR,
    (kDLUInt, 16): VTK_UNSIGNED_SHORT,
    (kDLUInt, 32): VTK_UNSIGNED_INT,
    (kDLUInt, 64): VTK_UNSIGNED_LONG_LONG,
}


class _DLDataType(ctypes.Structure):
    _fields_ = [("code", ctypes.c_uint8), ("bits", ctypes.c_uint8), ("lanes", ctypes.c_uint16)]


class _DLDevice(ctypes.Structure):
    _fields_ = [("device_type", ctypes.c_int32), ("device_id", ctypes.c_int32)]


class _DLTensor(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.c_void_p),
        ("device", _DLDevice),
        ("ndim", ctypes.c_int32),
        ("dtype", _DLDataType),
        ("shape", ctypes.POINTER(ctypes.c_int64)),
        ("strides", ctypes.POINTER(ctypes.c_int64)),
        ("byte_offset", ctypes.c_uint64),
    ]


class _DLManagedTensor(ctypes.Structure):
    _fields_ = [
        ("dl_tensor", _DLTensor),
        ("manager_ctx", ctypes.c_void_p),
        ("deleter", ctypes.CFUNCTYPE(None, ctypes.c_void_p)),
    ]


# DLPack v1.0. This is the only form that can say a buffer is read-only,
# and both directions need it: NumPy will only export a read-only array
# through it, and refuses to export at all over the legacy protocol -- so
# without this a round trip through NumPy is impossible.
#
# Note dl_tensor moves to the end. Reading one layout as the other
# misreads every field, so the two are never used interchangeably.
class _DLPackVersion(ctypes.Structure):
    _fields_ = [("major", ctypes.c_uint32), ("minor", ctypes.c_uint32)]


class _DLManagedTensorVersioned(ctypes.Structure):
    _fields_ = [
        ("version", _DLPackVersion),
        ("manager_ctx", ctypes.c_void_p),
        ("deleter", ctypes.CFUNCTYPE(None, ctypes.c_void_p)),
        ("flags", ctypes.c_uint64),
        ("dl_tensor", _DLTensor),
    ]


DLPACK_FLAG_BITMASK_READ_ONLY = 1 << 0


def _c_api(name, restype, *argtypes):
    """*name* from Python's C API, through a prototype of this module's own.

    ``ctypes.pythonapi.<name>`` is one object for the whole process: setting
    ``argtypes`` on it changes the calls of every other library that uses it,
    and theirs change ours. Warp, for one, passes the capsule itself
    (``py_object``) to PyCapsule_GetPointer where this module passes its
    address, so whichever was imported last broke the other's DLPack imports.
    A prototype of our own binds the same symbol and changes nothing shared.
    """
    return ctypes.PYFUNCTYPE(restype, *argtypes)((name, ctypes.pythonapi))


_PyCapsule_New = _c_api("PyCapsule_New", ctypes.py_object,
                        ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p)

# Raw pointers rather than py_object: the capsule destructor runs during
# teardown, where touching the capsule's own refcount can resurrect it.
_PyCapsule_IsValid = _c_api("PyCapsule_IsValid", ctypes.c_int,
                            ctypes.c_void_p, ctypes.c_char_p)
_PyCapsule_GetPointer = _c_api("PyCapsule_GetPointer", ctypes.c_void_p,
                               ctypes.c_void_p, ctypes.c_char_p)
_PyCapsule_SetName = _c_api("PyCapsule_SetName", ctypes.c_int,
                            ctypes.py_object, ctypes.c_char_p)
_Py_IncRef = _c_api("Py_IncRef", None, ctypes.py_object)


# ---------------------------------------------------------------------
# Export lifetime
# ---------------------------------------------------------------------
#
# Everything the exported capsule points at has to outlive the consumer:
# the descriptor holding the VTK array open, the managed tensor, and the
# shape and stride arrays. They are pinned here under a key.
#
# The key travels in manager_ctx, because that is the only thing DLPack
# gives the deleter. Keying this table by anything the deleter cannot
# recover means nothing is ever released and every export leaks -- device
# memory included.
#
# The consumer decides when the deleter runs, and that can be during
# interpreter shutdown, after this module's globals have been cleared:
# importing torch is enough to have this module torn down before __main__,
# so a tensor still referenced from a script is freed afterwards. The
# consumer then reads the deleter out of the managed tensor and calls it.
# So the table (which owns the managed tensors) and the callbacks must
# outlive the module, and the callbacks must not look anything up in its
# globals. They are made immortal, bind what they use when they are
# created, and do nothing once the interpreter is finalizing: leaking an
# export at exit is harmless, and calling back into a half torn-down module
# is not.

_CALLBACK = ctypes.CFUNCTYPE(None, ctypes.c_void_p)


def _immortal(obj):
    """Leak one reference to *obj*, so it outlives interpreter teardown."""
    _Py_IncRef(obj)
    return obj


def _shutdown_safe(function):
    """Wrap *function* as an immortal C callback that ignores null
    pointers and does nothing once the interpreter is finalizing."""
    is_finalizing = sys.is_finalizing

    def callback(pointer):
        if pointer and not is_finalizing():
            function(pointer)

    return _immortal(_CALLBACK(callback))


_pinned = _immortal({})
_next_key = 1  # 0 round-trips through c_void_p as None


def _releaser(struct):
    """Return a function dropping what was pinned for an export.

    *struct* says which layout to read: manager_ctx sits at a different
    offset in the two.
    """
    pinned, cast, pointer_type = _pinned, ctypes.cast, ctypes.POINTER(struct)

    def release(managed_ptr):
        pinned.pop(cast(managed_ptr, pointer_type).contents.manager_ctx, None)

    return release


_release = _releaser(_DLManagedTensor)
_release_versioned = _releaser(_DLManagedTensorVersioned)

# Called by the consumer when it is done with the tensor. The deleter is
# handed only a pointer and cannot tell the layouts apart, so there is one
# per layout.
_tensor_deleter = _shutdown_safe(_release)
_tensor_deleter_versioned = _shutdown_safe(_release_versioned)


def _unadopted_releaser():
    """Return a function releasing an export no consumer ever adopted.

    A consumer that takes the tensor renames the capsule to
    "used_dltensor" and takes over calling the deleter. A capsule
    collected still named "dltensor" was nobody's responsibility.
    """
    is_valid, get_pointer = _PyCapsule_IsValid, _PyCapsule_GetPointer
    release, release_versioned = _release, _release_versioned

    def release_unadopted(capsule_ptr):
        if is_valid(capsule_ptr, b"dltensor"):
            release(get_pointer(capsule_ptr, b"dltensor"))
        elif is_valid(capsule_ptr, b"dltensor_versioned"):
            release_versioned(get_pointer(capsule_ptr, b"dltensor_versioned"))

    return release_unadopted


_capsule_destructor = _shutdown_safe(_unadopted_releaser())


def supported_device_types():
    """DLPack device types this module can import, as a set of ints."""
    return set(_DEVICE_TO_SPACE)


def level_zero_handles():
    """The Level Zero handles VTK's device memory lives under, or ``None``.

    Returns ``{"driver": int, "device": int, "context": int}`` -- the
    ``ze_driver_handle_t``, ``ze_device_handle_t`` and ``ze_context_handle_t``
    of VTK's one Level Zero context: one given to
    ``vtkDeviceArrayFactory.SetLevelZeroContext``, else that of the SYCL queue
    Viskores runs on (VTK built with Viskores on Kokkos' SYCL backend, running
    on a Level Zero device), else one VTK makes on the first Level Zero GPU.
    ``None`` when there is none of these: no Level Zero loader or GPU.

    A producer allocates in this context so that its ``kDLOneAPI`` tensors
    are meaningful to VTK; see "Context" in the module documentation. The
    handles belong to whoever made them: use them, do not destroy them.
    """
    from vtkmodules.vtkCommonCore import vtkDeviceArrayFactory

    if not vtkDeviceArrayFactory.HasLevelZeroContext():
        viskores = _viskores_level_zero_handles()
        if viskores:
            # One context for VTK: its own device arrays use Viskores' too.
            vtkDeviceArrayFactory.SetLevelZeroContext(
                viskores["driver"], viskores["device"], viskores["context"])
    context = vtkDeviceArrayFactory.GetLevelZeroContextHandle()
    if not context:
        return None
    return {
        "driver": vtkDeviceArrayFactory.GetLevelZeroDriverHandle(),
        "device": vtkDeviceArrayFactory.GetLevelZeroDeviceHandle(),
        "context": context,
    }


def _viskores_level_zero_handles():
    """The Level Zero handles of the SYCL queue Viskores runs on, or ``None``."""
    try:
        from vtkmodules.vtkAcceleratorsVTKmCore import vtkmDataArrayFactory
    except ImportError:
        return None
    context = vtkmDataArrayFactory.GetLevelZeroContextHandle()
    if not context:
        return None
    return {
        "driver": vtkmDataArrayFactory.GetLevelZeroDriverHandle(),
        "device": vtkmDataArrayFactory.GetLevelZeroDeviceHandle(),
        "context": context,
    }


# ---------------------------------------------------------------------
# VTK -> DLPack
# ---------------------------------------------------------------------


def _device_id(descriptor, space):
    """The number of the device *descriptor*'s memory is on, or 0."""
    if space == "host":
        return 0
    from vtkmodules.vtkCommonCore import vtkDeviceArrayFactory

    if space == "level_zero":
        level_zero_handles()  # Viskores' context, not a new one, where VTK has it
    return max(vtkDeviceArrayFactory.GetDeviceOrdinal(descriptor), 0)


def vtk_to_dlpack(array, device_id=None, versioned=False):
    """Export a vtkDataArray as a DLPack capsule, without copying.

    The tensor is 2-D, ``(number of tuples, number of components)``, which
    is how the array is laid out. Single-component arrays are still 2-D
    with a trailing 1; reshape on the consumer side if you want 1-D.

    The array is kept alive for as long as the consumer holds the tensor,
    so it is safe to drop every other reference to it.

    *device_id* is the device the memory is on; by default VTK asks the
    vendor's runtime (see "Device ordinal" above).

    With *versioned*, produces a v1.0 tensor in a "dltensor_versioned"
    capsule instead of the legacy "dltensor" one. Consumers that ask for
    v1.0 need this: over the legacy protocol NumPy cannot tell whether
    writing is safe, so it marks the view read-only and then will not
    re-export it.

    Raises TypeError for a data type with no DLPack equivalent, and
    ValueError for an array with no accessible memory -- implicit and
    computed arrays have none to describe.
    """
    return _vtk_to_dlpack(array, device_id, versioned, ndim=2)


def _class_name(array):
    """The array's class name. Templated arrays report their C++ type name,
    mangled with GCC and Clang (``14vtkAffineArrayIdE``) and spelled out with
    MSVC (``class vtkAffineArray<double>``), so they give their Python one
    instead."""
    name = array.GetClassName()
    return name if name.isidentifier() else type(array).__name__


def _exportable(array):
    """The DLPack data type code and bits, the descriptors and the one
    descriptor of *array*'s memory, and its memory space.

    Raises TypeError for a data type with no DLPack equivalent, and
    ValueError for an array that isn't one buffer in a known memory space.
    """
    dl_type = _VTK_TO_DLPACK.get(array.GetDataType())
    if dl_type is None:
        raise TypeError(
            f"{_class_name(array)} has data type {array.GetDataTypeAsString()}, "
            f"which has no DLPack equivalent"
        )
    code, bits = dl_type

    descriptors = array.NewMemoryDescriptors()
    if descriptors is None or descriptors.GetNumberOfItems() == 0:
        if array.GetNumberOfValues() == 0:
            raise ValueError(f"{_class_name(array)} has no values, so no memory to describe.")
        raise ValueError(
            f"{_class_name(array)} exposes no memory to describe. Implicit and "
            f"computed arrays have none; use vtkArrayDispatch or a deep copy."
        )
    if descriptors.GetNumberOfItems() > 1:
        raise ValueError(
            "DLPack describes one contiguous buffer, but this array reports "
            f"{descriptors.GetNumberOfItems()} (an SoA layout). Convert it to AoS "
            "first, or export each component separately."
        )

    descriptor = descriptors.GetItemAsObject(0)
    space = descriptor.GetMemorySpace() or "host"
    if space not in _SPACE_TO_DEVICE:
        raise ValueError(f"unknown memory space {space!r}")
    return code, bits, descriptors, descriptor, space


def _vtk_to_dlpack(array, device_id, versioned, ndim):
    """vtk_to_dlpack(), as a 1-D tensor with *ndim* 1 (for a single-component
    array) or a 2-D one with *ndim* 2."""
    global _next_key

    code, bits, descriptors, descriptor, space = _exportable(array)
    device_type = _SPACE_TO_DEVICE[space]
    if device_id is None:
        device_id = _device_id(descriptor, space)

    n_tuples = array.GetNumberOfTuples()
    n_components = array.GetNumberOfComponents()

    if ndim == 1 and n_components == 1:
        shape = (ctypes.c_int64 * 1)(n_tuples)
        strides = (ctypes.c_int64 * 1)(1)
    else:
        ndim = 2
        shape = (ctypes.c_int64 * 2)(n_tuples, n_components)
        strides = (ctypes.c_int64 * 2)(n_components, 1)  # in elements, not bytes

    if versioned:
        managed = _DLManagedTensorVersioned()
        managed.version = _DLPackVersion(major=1, minor=0)
        managed.flags = 0  # a vtkDataArray is always writable
        capsule_name = b"dltensor_versioned"
        deleter = _tensor_deleter_versioned
    else:
        managed = _DLManagedTensor()
        capsule_name = b"dltensor"
        deleter = _tensor_deleter

    managed.dl_tensor.data = ctypes.c_void_p(descriptor.GetPointer())
    managed.dl_tensor.device = _DLDevice(device_type=device_type, device_id=device_id)
    managed.dl_tensor.ndim = ndim
    managed.dl_tensor.dtype = _DLDataType(code=code, bits=bits, lanes=1)
    managed.dl_tensor.shape = shape
    managed.dl_tensor.strides = strides
    managed.dl_tensor.byte_offset = 0

    key = _next_key
    _next_key += 1
    managed.manager_ctx = ctypes.c_void_p(key)
    managed.deleter = deleter

    # The descriptor is what holds the VTK array open; keeping the
    # descriptor keeps the array. `descriptors` is kept too so the
    # collection does not take its items down with it.
    _pinned[key] = (descriptors, descriptor, managed, shape, strides)

    # addressof, not byref: byref yields a temporary not tied to the capsule.
    return _PyCapsule_New(
        ctypes.addressof(managed),
        capsule_name,
        ctypes.cast(_capsule_destructor, ctypes.c_void_p),
    )


class DLPackArray:
    """Adapter exposing a vtkDataArray through the DLPack protocol.

    VTK arrays implement ``__dlpack__`` themselves, with their own shape.
    This adapter exports the 2-D ``(tuples, components)`` tensor of
    vtk_to_dlpack(), and takes a *device_id*:

        cupy.from_dlpack(DLPackArray(vtk_array))
        torch.from_dlpack(DLPackArray(vtk_array))
    """

    def __init__(self, array, device_id=None):
        self.array = array
        self.device_id = device_id

    def __dlpack__(self, *, stream=None, max_version=None, dl_device=None, copy=None):
        if copy is True:
            raise BufferError("vtk_to_dlpack exports a view; it cannot copy")
        versioned = max_version is not None and max_version[0] >= 1
        return vtk_to_dlpack(self.array, self.device_id, versioned=versioned)

    def __dlpack_device__(self):
        descriptors = self.array.NewMemoryDescriptors()
        if descriptors is None or descriptors.GetNumberOfItems() == 0:
            return (kDLCPU, 0)
        descriptor = descriptors.GetItemAsObject(0)
        space = descriptor.GetMemorySpace() or "host"
        device_id = self.device_id
        if device_id is None:
            device_id = _device_id(descriptor, space)
        return (_SPACE_TO_DEVICE.get(space, kDLCPU), device_id)


# ---------------------------------------------------------------------
# DLPack -> VTK
# ---------------------------------------------------------------------


def dlpack_to_vtk(source, name=None):
    """Import a DLPack tensor as a vtkDataArray, without copying.

    *source* may be a capsule or any object implementing ``__dlpack__`` --
    a CuPy array, a PyTorch tensor, a NumPy array.

    A 1-D tensor becomes a single-component array. A 2-D tensor becomes
    ``(tuples, components)``. Higher rank is rejected, since a
    vtkDataArray has no way to represent it.

    The tensor is held open for as long as the returned array lives, so the
    source can be dropped immediately.
    """
    # Host and device memory take the same route through the capsule. Handing
    # a host tensor to numpy.from_dlpack instead would be less code, but it
    # inherits whatever that numpy does with mutability: before 2.1 it has no
    # versioned protocol to ask for, so it marks *every* import read-only and
    # a perfectly writable tensor comes back unusable. The flag is in the
    # capsule, so it is read from there.
    capsule = _request_capsule(source)

    capsule_ptr = ctypes.cast(id(capsule), ctypes.c_void_p)
    if _PyCapsule_IsValid(capsule_ptr, b"dltensor_versioned"):
        capsule_name = b"dltensor_versioned"
        used_name = b"used_dltensor_versioned"
        struct = _DLManagedTensorVersioned
    elif _PyCapsule_IsValid(capsule_ptr, b"dltensor"):
        capsule_name = b"dltensor"
        used_name = b"used_dltensor"
        struct = _DLManagedTensor
    else:
        raise ValueError(
            "expected an unconsumed DLPack capsule; this one has already been "
            "taken by another consumer"
        )

    managed_ptr = _PyCapsule_GetPointer(capsule_ptr, capsule_name)
    managed = ctypes.cast(managed_ptr, ctypes.POINTER(struct)).contents
    tensor = managed.dl_tensor

    if struct is _DLManagedTensorVersioned:
        if managed.version.major > 1:
            raise ValueError(
                f"DLPack v{managed.version.major}.{managed.version.minor} tensor is "
                f"newer than this module understands (v1.0)"
            )
        if managed.flags & DLPACK_FLAG_BITMASK_READ_ONLY:
            # A vtkDataArray has no read-only state, so wrapping this would
            # hand out a writable array over memory the producer says must
            # not be written -- and the producer may have it on a const page.
            raise ValueError(
                "the tensor is read-only, and a vtkDataArray cannot represent "
                "that. Copy the source first if you want a VTK array from it."
            )

    if tensor.device.device_type == kDLMetal:
        raise ValueError(
            "Metal tensors cannot be wrapped: their data pointer is the MTLBuffer "
            "object, not memory the host can read. Copy the tensor to the CPU "
            "first (for PyTorch, tensor.cpu())."
        )

    if not tensor.data:
        raise ValueError("the tensor has a null data pointer")

    if tensor.ndim not in (1, 2):
        raise ValueError(
            f"a vtkDataArray is 2-D at most (tuples x components); got ndim={tensor.ndim}"
        )

    vtk_type = _DLPACK_TO_VTK.get((tensor.dtype.code, tensor.dtype.bits))
    if vtk_type is None:
        raise TypeError(
            f"no VTK type for DLPack dtype (code={tensor.dtype.code}, "
            f"bits={tensor.dtype.bits}, lanes={tensor.dtype.lanes})"
        )
    if tensor.dtype.lanes != 1:
        raise TypeError(f"vectorized DLPack dtypes are not supported (lanes={tensor.dtype.lanes})")

    n_tuples = tensor.shape[0]
    n_components = tensor.shape[1] if tensor.ndim == 2 else 1

    if tensor.strides:
        expected = (n_components, 1) if tensor.ndim == 2 else (1,)
        actual = tuple(tensor.strides[i] for i in range(tensor.ndim))
        if actual != expected:
            raise ValueError(
                f"only C-contiguous tensors can be wrapped without copying; "
                f"strides {actual} != {expected}. Make the source contiguous first."
            )

    space = _DEVICE_TO_SPACE.get(tensor.device.device_type)
    if space is None:
        raise ValueError(f"unsupported DLPack device type {tensor.device.device_type}")

    itemsize = tensor.dtype.bits // 8
    size_in_bytes = n_tuples * n_components * itemsize
    pointer = (tensor.data or 0) + tensor.byte_offset

    # From here the imported array owns the tensor: the source may be
    # dropped, and the deleter runs when VTK is finished. Registering renames
    # the capsule to mark it consumed, so no one else -- including its own
    # destructor -- releases it too.
    key = _register_adopted(capsule, managed_ptr, struct, used_name)

    if space == "host":
        array = _wrap_host(key, vtk_type, n_tuples, n_components, pointer, tensor.ndim)
    else:
        descriptor = vtkMemoryDescriptor()
        descriptor.Set(pointer, size_in_bytes, space, "data")
        _hold_via_descriptor(descriptor, key)
        array = _wrap_descriptor(descriptor, vtk_type, n_tuples, n_components, space)
    if name is not None:
        array.SetName(name)
    return array


def _request_capsule(source):
    """Get a capsule from *source*, preferring the versioned protocol.

    Asking for v1.0 first matters: NumPy refuses to export a read-only
    array over the legacy protocol, because that protocol cannot say so.
    A producer predating v1.0 raises TypeError, so fall back.
    """
    if not hasattr(source, "__dlpack__"):
        return source
    try:
        return source.__dlpack__(max_version=(1, 0))
    except TypeError:
        pass
    # A legacy-only producer. NumPy before 2.1 is one, and it will not
    # export a read-only array this way at all -- the legacy tensor has
    # nowhere to record it, so rather than lie it raises BufferError. That
    # is the same refusal dlpack_to_vtk makes on the versioned read-only
    # flag, so it is reported the same way rather than as a BufferError
    # escaping from a layer the caller never asked about.
    try:
        return source.__dlpack__()
    except BufferError as exc:
        raise ValueError(
            f"the source refused to export over the legacy DLPack protocol "
            f"({exc}). A read-only tensor is the usual reason; a vtkDataArray "
            f"cannot represent one, so copy the source first."
        ) from exc


# Capsules adopted from consumers, keyed the same way as exports.
_adopted = {}
_next_adopted_key = 1


def _release_adopted(key):
    """Drop the hold on an adopted tensor, calling the producer's deleter."""
    entry = _adopted.pop(key, None)
    if entry is None:
        return
    _capsule, managed_ptr, struct = entry
    managed = ctypes.cast(managed_ptr, ctypes.POINTER(struct)).contents
    if managed.deleter:
        managed.deleter(managed_ptr)


def _register_adopted(capsule, managed_ptr, struct, used_name):
    """Take ownership of *capsule*, and return the key that releases it.

    Renaming the capsule is what marks it consumed: from here its own
    destructor leaves it alone, and releasing it is this module's job.
    """
    global _next_adopted_key

    _PyCapsule_SetName(capsule, used_name)

    key = _next_adopted_key
    _next_adopted_key += 1
    _adopted[key] = (capsule, managed_ptr, struct)
    return key


def _hold_via_descriptor(descriptor, key):
    """Release the tensor keyed *key* when *descriptor* is destroyed."""
    # SetReleaseAddress, not SetRelease: the latter takes a function
    # pointer, which the wrapping tools cannot express, so it does not
    # exist on the Python side at all.
    #
    # The release goes through VTK's C function rather than a ctypes
    # callback: the hold can end after the interpreter has finalized (VTK
    # deletes the objects still alive at exit from a Py_AtExit hook), and a
    # ctypes callback would then enter a dead interpreter. The C function
    # checks first and leaks instead. Its context is a callable carrying a
    # reference of its own, which it drops after the call.
    release = functools.partial(_release_adopted, key)
    _Py_IncRef(release)
    descriptor.SetReleaseAddress(release_callable_address(), id(release))


class _HostTensor:
    """Shows an imported host tensor to numpy, and holds it open.

    numpy.asarray() of this builds a view whose base is this object, so the
    tensor stays open for exactly as long as anything is looking at the
    memory, and is released once nothing is.

    The hold is this object's own lifetime, rather than the
    vtkMemoryDescriptor release callback the device path uses. That callback
    is a ctypes trampoline invoked from a C++ destructor, and a vtkObject can
    outlive Py_Finalize: reaching for the GIL then crashes inside
    PyGILState_Ensure instead of releasing anything. Python finalization runs
    while the interpreter is still up, and the worst it can do is leak.

    The array interface is what makes the view writable. Nothing here asks
    the producer about mutability; dlpack_to_vtk has already read the
    read-only flag off the capsule and refused if it was set.
    """

    def __init__(self, key, pointer, shape, dtype):
        self._key = key
        self.__array_interface__ = {
            "version": 3,
            "data": (pointer, False),  # False: writable
            "shape": shape,
            "typestr": dtype.str,
        }

    def __del__(self):
        _release_adopted(self._key)


def _wrap_host(key, vtk_type, n_tuples, n_components, pointer, ndim):
    """Build the array from a host pointer, via numpy.

    Host memory does not go through Viskores, and must not: plain VTK builds
    have no vtkmDataArrayFactory, and host tensors are the common case.
    numpy is only the vehicle -- numpy_to_vtk(deep=False) points a
    vtkAOSDataArrayTemplate at the buffer and keeps the view alive -- and the
    dtype comes from the same VTK type the device path derived, so the two
    agree on what the tensor holds.
    """
    import numpy

    from vtkmodules.util import numpy_support

    dtype = numpy.dtype(numpy_support.get_numpy_array_type(vtk_type))
    shape = (n_tuples, n_components) if ndim == 2 else (n_tuples,)
    view = numpy.asarray(_HostTensor(key, pointer, shape, dtype))
    return numpy_support.numpy_to_vtk(view, deep=False, array_type=vtk_type)


def _device_array_factories(space):
    """The factories that can hold *space*'s memory, in the order to try them:
    Viskores' where VTK was built with it for that memory, then VTK's own where
    the vendor's driver loads. ``VTK_DLPACK_DEVICE_ARRAYS=vtk`` puts VTK's own
    first."""
    from vtkmodules.vtkCommonCore import vtkDeviceArrayFactory

    try:
        from vtkmodules.vtkAcceleratorsVTKmCore import vtkmDataArrayFactory
    except ImportError:
        vtkmDataArrayFactory = None
    if space == "level_zero":
        # Settle VTK's context first: Viskores' where it has one. Viskores
        # reads only its own, so memory of a context a producer gave VTK
        # instead goes to VTK's arrays.
        handles = level_zero_handles()
        viskores = _viskores_level_zero_handles()
        if viskores and handles and viskores["context"] != handles["context"]:
            vtkmDataArrayFactory = None

    factories = [vtkmDataArrayFactory, vtkDeviceArrayFactory]
    if os.environ.get("VTK_DLPACK_DEVICE_ARRAYS") == "vtk":
        factories.reverse()
    available = [
        factory()
        for factory in factories
        if factory is not None and factory.IsMemorySpaceAvailable(space)
    ]
    if available:
        return available
    raise RuntimeError(
        f"importing {space!r} memory needs its driver or runtime (VTK holds "
        f"CUDA, HIP and Level Zero memory itself) or VTK built with Viskores "
        f"for that memory (-DVTK_MODULE_ENABLE_VTK_AcceleratorsVTKmCore=YES); "
        f"only host tensors can be wrapped otherwise"
    )


def _wrap_descriptor(descriptor, vtk_type, n_tuples, n_components, space):
    """Build the array from a device pointer, with the first factory that can.

    A factory being available says only that it was built for the memory, not
    that it works on this machine: Viskores' is available wherever a device
    adapter for the space was compiled in. So a factory that fails hands the
    memory to the next one, its errors kept for the message should all fail.
    """
    from vtkmodules.util.misc import calldata_type
    from vtkmodules.util.vtkConstants import VTK_STRING

    factories = _device_array_factories(space)
    failures = []
    for index, factory in enumerate(factories):
        factory.SetNumberOfTuples(n_tuples)
        factory.SetNumberOfComponents(n_components)
        factory.SetDataType(vtk_type)
        factory.AddBuffer(descriptor)

        # A factory with another behind it reports to failures rather than
        # printing an error the next one may make moot.
        errors = []
        observer = None
        if index + 1 < len(factories):

            @calldata_type(VTK_STRING)
            def record(caller, event, message, errors=errors):
                # The last line, past "vtkClass (0x...): ", is the reason.
                errors.append(message.strip().splitlines()[-1].split("): ", 1)[-1])

            observer = factory.AddObserver("ErrorEvent", record)
        try:
            array = factory.CreateArray()
        finally:
            if observer is not None:
                factory.RemoveObserver(observer)
        if array is not None:
            return array
        reason = f" ({'; '.join(errors)})" if errors else ""
        failures.append(factory.GetClassName() + reason)
        if not descriptor.HasOwnership():
            # The factory took the hold on the tensor and dropped it on the way
            # out, so the memory may be gone: no one else may wrap it.
            break
    raise RuntimeError(
        f"could not wrap {space!r} memory as an array "
        f"({n_tuples} tuples x {n_components} components, VTK type {vtk_type}); "
        f"tried " + " and ".join(failures)
    )
