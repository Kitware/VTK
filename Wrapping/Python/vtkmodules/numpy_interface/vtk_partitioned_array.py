"""VTKPartitionedArray — numpy-compatible wrapper for composite datasets.

This module provides the VTKPartitionedArray class that manages a set of
arrays of the same name contained within a composite dataset.  Its main
purpose is to provide a Numpy-type interface to composite data arrays which
are naturally nothing but a collection of vtkDataArrays.

It also registers __array_function__ overrides so that standard numpy calls
(``numpy.sum``, ``numpy.max``, etc.) are dispatched correctly when handed
a VTKPartitionedArray.
"""
import warnings

import numpy
import operator
from typing import Generator, List, Tuple, Union
from math import ceil

from .utils import ArrayAssociation, NoneArray, reshape_append_ones
from ._vtk_array_mixin import make_override_registry


# A block can be a scalar, such as the per-block results of
# functions.max_per_block(). It counts as one element.
def _block_shape(block):
    """The shape of a block. Uses the block's own shape when it has one:
    numpy.shape() would make implicit VTK arrays compute all their values."""
    shp = getattr(block, "shape", None)
    if shp is None:
        shp = numpy.shape(block)
    return tuple(shp)


def _block_dtype(block):
    """The dtype of a block, which can be a Python number."""
    dtype = getattr(block, "dtype", None)
    return dtype if dtype is not None else numpy.result_type(block)


def _block_len(block):
    """Number of tuples in a block: 0 for NoneArray, 1 for a scalar."""
    if block is NoneArray:
        return 0
    shp = _block_shape(block)
    return shp[0] if shp else 1


def _block_values(block):
    """A block as something that can be indexed along its first axis."""
    if _block_shape(block) == ():
        return numpy.atleast_1d(block)
    return block


def _same_blocks(a, b):
    """Whether two partitioned arrays split their tuples the same way."""
    return (len(a.arrays) == len(b.arrays)
            and [_block_len(x) for x in a.arrays] == [_block_len(x) for x in b.arrays])


def _is_per_block(array):
    """Whether array holds per-block results, as the *_per_block() functions
    of vtkmodules.util.functions return them: a block holds values for its
    whole block, such as the sums of its tuples, not values per tuple."""
    return isinstance(array, VTKPartitionedArray) and array._per_block


def _mark_per_block(array):
    """Mark a partitioned array as holding per-block results. Returns it."""
    if isinstance(array, VTKPartitionedArray):
        array._per_block = True
    return array


def _per_block_results(a, b):
    """Whether two partitioned arrays pair block by block: one of them holds
    per-block results (a block of sum_per_block() holds the sums of one
    block, one of count_per_block() its count) and they have as many blocks.
    Their lengths can't tell: the per-block means of 3-component tuples in 2
    blocks are as long as 6 tuples."""
    return ((_is_per_block(a) or _is_per_block(b))
            and len(a.arrays) == len(b.arrays))


def _with_ndim(block, ndim):
    """A block given leading dimensions of size 1 up to ndim. Paired with
    per-block results, a block's operator then broadcasts as numpy does: it
    would pair a 1-D operand as long as its tuples with the tuples, so the
    means of a 3-tuple block would go with its tuples, not its components."""
    shape = _block_shape(block)
    if len(shape) >= ndim:
        return block
    return numpy.asanyarray(block).reshape((1,) * (ndim - len(shape)) + shape)


def _pair_per_block(blocks, op):
    """op applied to the blocks of each block index, given as many
    dimensions as numpy would give them; NoneArray where any is NoneArray."""
    res = []
    for group in zip(*blocks):
        if _builtin_any(b is NoneArray for b in group):
            res.append(NoneArray)
            continue
        ndim = _builtin_max(len(_block_shape(b)) for b in group)
        group = [_with_ndim(b, ndim) for b in group]
        group[0] = _with_mask_support(group[0], next(
            (b for b in group[1:] if isinstance(b, numpy.ma.MaskedArray)), None))
        res.append(op(*group))
    return res


def _as_operand(value):
    """Turn sequences such as lists and ranges into arrays; leave arrays,
    VTK arrays and scalars as they are."""
    if (value is NoneArray or numpy.isscalar(value)
            or getattr(value, "shape", None) is not None):
        return value
    try:
        array = numpy.asarray(value)
    except (TypeError, ValueError):
        return value
    return array if array.ndim > 0 and array.dtype != object else value


def _with_mask_support(block, value):
    """A VTK block's operators convert a masked operand to a plain array, which
    drops its mask; give them the block as a numpy array instead."""
    if isinstance(value, numpy.ma.MaskedArray) and not isinstance(block, numpy.ndarray):
        return numpy.asarray(block)
    return block


def _is_block_index(index):
    """Whether index is per-block indices, one partitioned array per
    dimension, as numpy.nonzero() returns them."""
    return (isinstance(index, tuple) and len(index) > 0
            and _builtin_all(isinstance(i, VTKPartitionedArray) for i in index))


def _broadcast_value(value, shape):
    """numpy.broadcast_to(), keeping the mask of a masked array."""
    if isinstance(value, numpy.ma.MaskedArray):
        return numpy.ma.MaskedArray(
            numpy.broadcast_to(value.data, shape),
            mask=numpy.broadcast_to(numpy.ma.getmaskarray(value), shape))
    return numpy.broadcast_to(value, shape)


def _join_blocks(array):
    """The values of a partitioned array as one array. Keeps the masks of
    masked blocks, which numpy.asarray() drops."""
    blocks = [b for b in array.arrays if b is not NoneArray]
    if _builtin_any(isinstance(b, numpy.ma.MaskedArray) for b in blocks):
        return numpy.ma.concatenate([numpy.ma.atleast_1d(b) for b in blocks])
    return numpy.asarray(array)


def _write_block(array, bi, value):
    """array[bi] = value for a block and a tuple of index arrays. The setter
    of SOA arrays takes rows and one component, so write those one by one."""
    from .vtk_soa_array import VTKSOAArray
    if not isinstance(array, VTKSOAArray):
        array[bi[0] if len(bi) == 1 else bi] = value
        return
    value = numpy.asarray(value)
    nc = array.GetNumberOfComponents()
    if len(bi) == 2:
        rows, cols = bi[0], numpy.asarray(bi[1]) % nc
        for c in range(nc):
            selected = cols == c
            array[rows[selected], c] = value[selected]
    elif nc == 1:
        array[bi[0], 0] = value
    else:
        for c in range(nc):
            array[bi[0], c] = value[..., c]


def _operand_dtype(operand):
    """The dtype numpy would see for an operand of where(), or the operand
    itself for a Python number, which numpy treats as weakly typed."""
    if isinstance(operand, VTKPartitionedArray):
        dtypes = [_block_dtype(a) for a in operand.arrays if a is not NoneArray]
        return numpy.result_type(*dtypes) if dtypes else None
    if isinstance(operand, (bool, int, float, complex)):
        return operand
    dtype = getattr(operand, "dtype", None)
    return dtype if dtype is not None else numpy.asarray(operand).dtype


# Save builtins before they are shadowed by the override functions below.
_builtin_min = min
_builtin_max = max
_builtin_sum = sum
_builtin_all = all
_builtin_any = any

# ---------------------------------------------------------------------------
# Numpy __array_function__ dispatch registry
# ---------------------------------------------------------------------------
PARTITIONED_OVERRIDE, _override_numpy = make_override_registry()


class VTKPartitionedArray(object):
    """This class manages a set of arrays of the same name contained
    within a composite dataset. Its main purpose is to provide a
    Numpy-type interface to composite data arrays which are naturally
    nothing but a collection of vtkDataArrays. A VTKPartitionedArray
    makes such a collection appear as a single Numpy array and support
    all array operations that this module and the associated algorithm
    module support. Note that this is not a subclass of a Numpy array
    and as such cannot be passed to native Numpy functions. Instead
    VTK modules should be used to process composite arrays.
    """

    # Class-level default so _set_dataset() can read the holder before
    # __init__ has assigned one.
    _dataset = None

    # Whether this holds per-block results; the *_per_block() functions of
    # vtkmodules.util.functions set it. See _per_block_results().
    _per_block = False

    def __init__(self, arrays = None, dataset = None, name = None,
                 association = None):
        """Construct a composite array given a container of
        arrays, a dataset, name and association. It is sufficient
        to define a container of arrays to define a composite array.
        It is also possible to initialize an array by defining
        the dataset, name and array association. In that case,
        the underlying arrays are resolved from the composite dataset
        during construction. It is recommended to use the latter method
        when initializing from an existing composite dataset.

        Only a weak reference to the dataset is kept, so the composite
        dataset is not kept alive by the arrays it hands out."""
        self._arrays = [] if arrays is None else arrays
        self.dataset = dataset
        self.name = name
        validAssociation = True
        if association == None:
            for array in self._arrays:
                if hasattr(array, "association"):
                    if association == None:
                        association = array.association
                    elif array.association and association != array.association:
                        validAssociation = False
                        break
        if validAssociation:
            self.association = association
        else:
            self.association = ArrayAssociation.FIELD
        # Resolve the per-block arrays up front. The dataset is only held
        # weakly, so it may not be around the next time this array is used.
        self._init_from_composite()

    # ---- metadata management ------------------------------------------------
    def _set_dataset(self, dataset):
        """Store a weak reference to the owning composite dataset.

        The reference must stay weak: this is a child-to-parent back
        reference, and a strong one would be pinned in vtkPythonUtil's ghost
        map once this wrapper is released, leaking the whole dataset.
        """
        if dataset is None:
            self._dataset = None
            return
        # Reuse the existing holder rather than allocating a new one.
        ref = self._dataset
        if ref is None:
            from ..vtkCommonCore import vtkWeakReference
            ref = vtkWeakReference()
            self._dataset = ref
        ref.Set(dataset)

    @property
    def dataset(self):
        """Return the owning composite dataset (dereferenced from weak ref)."""
        if self._dataset is not None:
            return self._dataset.Get()
        return None

    @dataset.setter
    def dataset(self, value):
        self._set_dataset(value)

    def _init_from_composite(self):
        """Populate the per-block arrays from the composite dataset.

        Called once from __init__. The dataset is only held weakly, so the
        blocks cannot be resolved lazily the first time they are needed."""
        dataset = self.dataset
        if dataset is None or self.name is None:
            return

        self._arrays = []
        for ds in dataset:
            # Use the data_model properties (point_data/cell_data/field_data)
            # which set .dataset and .association on the returned FieldDataBase,
            # ensuring the per-block arrays get metadata propagated via get_array.
            if self.association == 0:   # POINT
                dsa = ds.point_data
            elif self.association == 1: # CELL
                dsa = ds.cell_data
            else:
                dsa = ds.field_data
            self._arrays.append(dsa[self.name])

    def _get_size(self):
        """Returns the number of elements in the array. A scalar block, such
        as a Python number, is one element. Uses the blocks' shapes, so
        implicit arrays don't compute their values."""
        size = 0
        for a in self._arrays:
            if a is not NoneArray:
                size += int(numpy.prod(_block_shape(a)))
        return size

    size = property(_get_size)

    def _get_arrays(self):
        """Returns the internal container of VTKArrays."""
        return self._arrays

    arrays = property(_get_arrays)

    def __setitem__(self, index, value) -> None:
        """Setter overwritten to defer indexing to underlying VTKArrays.
        For the most part, this will behave like Numpy."""
        if _is_block_index(index):
            self._set_block_index(index, value)
            return
        # A scalar block can't be written in place: write a one-element
        # array in its place, then make it a scalar again.
        scalars = [k for k, a in enumerate(self._arrays)
                   if a is not NoneArray and _block_shape(a) == ()]
        if not scalars:
            self._set_item(index, value)
            return
        saved = list(self._arrays)
        for k in scalars:
            self._arrays[k] = numpy.atleast_1d(numpy.asarray(saved[k])).copy()
        try:
            self._set_item(index, value)
        except BaseException:
            self._arrays[:] = saved
            raise
        for k in scalars:
            self._arrays[k] = self._arrays[k][0]

    def _set_item(self, index, value):
        """__setitem__() for blocks that are arrays."""
        partition_sizes = [_block_len(a) for a in self._arrays]
        offsets = numpy.cumsum([0] + partition_sizes)
        total_size = offsets[-1]

        if isinstance(index, VTKPartitionedArray):
            for array, idx in zip(self._arrays, index._arrays):
                if array is not NoneArray:
                    array[idx] = value
        elif isinstance(index, (numpy.ndarray, list)):
            index = numpy.asarray(index)
            if index.dtype == bool and index.shape == self.shape:
                for array_id, array in enumerate(self._arrays):
                    if array is NoneArray:
                        continue
                    start = offsets[array_id]
                    end   = offsets[array_id + 1]
                    local_mask = index[start:end]
                    array[local_mask] = value
            elif index.ndim == 0:
                self.__setitem__(int(index), value)
            elif index.ndim == 1:
                index = numpy.where(index < 0, index + total_size, index)
                for i, array in enumerate(self._arrays):
                    if array is NoneArray:
                        continue
                    idx_mask = numpy.logical_and(index >= offsets[i], index < offsets[i+1])
                    whr = numpy.nonzero(idx_mask)
                    array[index[whr]-offsets[i]] = value
            else:
              raise IndexError(f"Unsupported index type: {type(index)}")
        else:
          if not isinstance(index, tuple):
              index = (index,)
          global_index = index[0]
          remaining_indices = index[1:]

          if isinstance(global_index, int):
              chunk_idx, local_idx = self._global_to_local_id(global_index, total_size, offsets)
              # In one step: block[local_idx] of a 1-D block is a copy.
              if remaining_indices:
                  self._arrays[chunk_idx][(local_idx,) + tuple(remaining_indices)] = value
              else:
                  self._arrays[chunk_idx][local_idx] = value
          elif isinstance(global_index, slice):
              for array, offset, size in zip(self._arrays, offsets, partition_sizes):
                  if array is NoneArray:
                      continue
                  local_slice = self._slice_intersection(global_index, offset, size, total_size)
                  if local_slice is not None:
                      array[(local_slice,) + remaining_indices] = value
          else:
              raise TypeError(f"Unsupported index type: {type(index)}")

    def _set_block_index(self, index, value):
        """Assign through per-block indices, as numpy.nonzero() returns them.
        The value broadcasts against the whole selection, as in numpy. If a
        block can't be written, it and the blocks written before it are
        restored."""
        block_indices = [tuple(i._arrays[k] for i in index)
                         for k in range(len(self._arrays))]
        counts = [0 if array is NoneArray or _builtin_any(i is NoneArray for i in bi)
                  else _block_len(bi[0])
                  for array, bi in zip(self._arrays, block_indices)]
        reference = next((a for a in self._arrays if a is not NoneArray), None)
        trailing = () if reference is None else _block_shape(reference)[len(index):]
        shape = (_builtin_sum(counts),) + trailing
        # Copy the value, which can be a view of a block written below.
        value = numpy.array(_join_blocks(value) if isinstance(value, VTKPartitionedArray)
                            else value, subok=True)
        # As in numpy, the value can have extra leading dimensions of length 1.
        while value.ndim > len(shape) and value.shape[0] == 1:
            value = value[0]
        value = _broadcast_value(value, shape)
        value_offsets = numpy.cumsum([0] + counts)

        undo = []
        try:
            for k, (array, bi) in enumerate(zip(self._arrays, block_indices)):
                if counts[k] == 0:
                    continue
                v = value[value_offsets[k]:value_offsets[k + 1]]
                if _block_shape(array) == ():
                    # A scalar block can't be written in place; replace it.
                    block = numpy.atleast_1d(numpy.asarray(array)).copy()
                    block[bi] = v
                    self._arrays[k] = block[0]
                    undo.append(lambda k=k, old=array: self._arrays.__setitem__(k, old))
                else:
                    # Before writing: an SOA block is written one component
                    # at a time, and can fail after some are written.
                    old = _block_values(array)[bi]
                    undo.append(lambda a=array, bi=bi, old=old: _write_block(a, bi, old))
                    _write_block(array, bi, v)
        except BaseException:
            for restore in reversed(undo):
                # A block that couldn't be written at all, such as an
                # implicit array, can't be restored either. The other
                # blocks still are, and the original error is raised.
                try:
                    restore()
                except Exception:
                    pass
            raise

    def __getitem__(self, index) -> Union[List, "VTKPartitionedArray", numpy.ndarray]:
        """Getter overwritten to refer indexing to underlying VTKArrays.
        For the most part, this will behave like Numpy."""
        if _is_block_index(index):
            # Per-block indices, one partitioned array per dimension, as
            # numpy.nonzero() returns them.
            res = []
            for k, array in enumerate(self._arrays):
                block_index = tuple(i._arrays[k] for i in index)
                if array is NoneArray or _builtin_any(i is NoneArray for i in block_index):
                    res.append(NoneArray)
                else:
                    res.append(_block_values(array)[block_index])
            return VTKPartitionedArray(res, dataset=self.dataset)

        empty = True
        for a in self._arrays:
            if a is not NoneArray:
                empty = False
                dtype = _block_dtype(a)
                output_shape = _block_shape(a)[1:]
                break
        if len(self._arrays) == 0 or empty:
            raise IndexError("Index out of bounds")

        partition_sizes = [_block_len(a) for a in self._arrays]
        offsets = numpy.cumsum([0] + partition_sizes)
        total_size = offsets[-1]

        if isinstance(index, VTKPartitionedArray):
            res = []
            for array, idx in zip(self._arrays, index._arrays):
                if array is not NoneArray:
                    res.append(array.__getitem__(idx))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(res, dataset=self.dataset)

        if isinstance(index, (numpy.ndarray, list)):
            index = numpy.asarray(index)
            if index.ndim == 0:
                return self[int(index)]
            elif index.ndim == 1:
                index = numpy.where(index < 0, index + total_size, index)
                res = numpy.empty(index.shape + output_shape, dtype=dtype)
                for i, array in enumerate(self._arrays):
                    if array is NoneArray:
                        continue
                    idx_mask = numpy.logical_and(index >= offsets[i], index < offsets[i+1])
                    whr = numpy.nonzero(idx_mask)
                    res[whr] = _block_values(array)[index[whr]-offsets[i]]
                return res
            else:
                raise IndexError("Only 1D Numpy or list indexing is supported for now")

        if not isinstance(index, tuple):
            index = (index,)

        global_index = index[0]
        remaining_indices = index[1:]

        if isinstance(global_index, int):
            chunk_idx, local_idx = self._global_to_local_id(global_index, total_size, offsets)
            result = _block_values(self._arrays[chunk_idx])[local_idx]
            if remaining_indices:
                result = result[tuple(remaining_indices)]
            return result

        if isinstance(global_index, slice):
            step = global_index.step if global_index.step is not None else 1
            result = [NoneArray] * len(self._arrays)
            i = 0
            for (array, offset, size) in zip(self._arrays, offsets, partition_sizes):
                if array is NoneArray:
                    i += 1
                    continue
                local_slice = self._slice_intersection(global_index, offset, size, total_size)
                if local_slice is not None:
                    part = _block_values(array)[local_slice]
                    if remaining_indices:
                        # Slice all dimensions of the array except the first one
                        part = part[(slice(0, None, None),) + remaining_indices]
                    if step > 0:
                        result[i] = part
                    if step < 0:
                        result[-i-1] = part
                    i += 1
            return self.__class__(result, dataset=self.dataset, association=self.association)

        if isinstance(global_index, numpy.ndarray):
            return self[numpy.concatenate([array for array in index])]

        raise TypeError(f"Unsupported index type: {type(index)}")

    def _global_to_local_id(self, global_index, total_size, offsets):
        """Returns the chunk index and the local index of the chunk from the global index"""
        if global_index < 0:
            global_index += total_size
        if not (0 <= global_index < total_size):
            raise IndexError("Index out of bounds")
        i = numpy.searchsorted(offsets, global_index, side='right') - 1
        return i, global_index - offsets[i]

    def _slice_intersection(self, global_slice, chunk_offset, chunk_size, total_length):
        """Returns a local slice into the chunk for the global_slice, or None if no overlap.
        Handles both positive and negative steps."""
        start, stop, step = global_slice.indices(total_length)
        chunk_start = chunk_offset
        chunk_end   = chunk_offset + chunk_size

        if step > 0:
            # Find the first global index in the slice that is in the chunk.
            if start < chunk_start:
                offset_steps = (chunk_start - start + step - 1) // step
                first = start + offset_steps * step
            else:
                first = start
            if first >= stop or first >= chunk_end:
                return None

            # Find the last global index in the slice that is in the chunk.
            max_possible = _builtin_min(stop, chunk_end)
            if first > max_possible:
                last = first
            else:
                num_steps = ceil((max_possible - first) / step)
                last = first + num_steps * step

        else:
            # Find the first global index in the slice that is in the chunk.
            if start >= chunk_end:
                first = chunk_end - 1
                remainder = (start - first) % (-step)
                if remainder != 0:
                    first = first - ( (-step) - remainder )
            else:
                first = start
            if first < chunk_start or first <= stop:
                return None

            # Find the last global index in the slice that is in the chunk.
            if chunk_start > stop:
                last = chunk_start - 1
            else:
                num_steps = ceil((start - chunk_start) / (-step))
                last = start + num_steps * step
                if last <= chunk_start:
                    last = chunk_start
            if last > first or last < stop:
                return None

        # Global to local indices
        local_first = first - chunk_offset
        local_last = last - chunk_offset
        local_last = local_last if local_last != -1 else None # For negative steps

        return slice(local_first, local_last, step)


    def _binop(self, other, op, reverse=False):
        """Used to implement numpy-style numerical operations such as __add__,
        __mul__, etc. ``reverse`` is for the reflected operators, where the
        other operand comes first.

        The result is what one VTK array holding all the tuples would give:
        an operand of a different number of dimensions whose length is the
        number of tuples goes with the tuples, and anything else broadcasts
        as in numpy. The decision uses the shapes of the whole arrays, never
        of a block, so it doesn't depend on how the tuples are split.
        """
        def apply(a, b):
            return op(b, a) if reverse else op(a, b)

        def finish(res):
            return VTKPartitionedArray(
                res, dataset=self.dataset, association=self.association)

        # Per-block results pair block by block, and any operand that isn't
        # partitioned goes whole to every block of per-block results. The
        # result holds per-block results if all the partitioned operands do,
        # as the sums divided by the counts in mean_per_block().
        if isinstance(other, VTKPartitionedArray) and _per_block_results(self, other):
            res = finish(_pair_per_block(
                (other.arrays, self._arrays) if reverse else (self._arrays, other.arrays), op))
            return (_mark_per_block(res)
                    if _is_per_block(self) and _is_per_block(other) else res)
        if _is_per_block(self) and not isinstance(other, VTKPartitionedArray):
            other = _as_operand(other)
            others = [other] * len(self._arrays)
            return _mark_per_block(finish(_pair_per_block(
                (others, self._arrays) if reverse else (self._arrays, others), op)))

        if isinstance(other, VTKPartitionedArray) and not _same_blocks(self, other):
            # Partitioned differently: line its tuples up with these blocks.
            other = numpy.asanyarray(other)
        if isinstance(other, VTKPartitionedArray):
            res = []
            for a, b in zip(self._arrays, other.arrays):
                if a is NoneArray or b is NoneArray:
                    res.append(NoneArray)
                else:
                    l = reshape_append_ones(b, a) if reverse else reshape_append_ones(a, b)
                    res.append(op(l[0], l[1]))
            return finish(res)

        other = _as_operand(other)
        # Read the shape without converting the operand, which could be an
        # implicit VTK array.
        oshape = getattr(other, "shape", None)
        if oshape is None or len(oshape) == 0:
            # A scalar.
            return finish([NoneArray if a is NoneArray else apply(a, other)
                           for a in self._arrays])
        oshape = tuple(oshape)
        sizes = [_block_len(a) for a in self._arrays]
        total = _builtin_sum(sizes)
        sshape = self.shape

        # One VTK array pairs a 1-D operand as long as the other's first
        # dimension with its tuples, by giving it trailing dimensions.
        if len(sshape) == 1 and len(oshape) > 1 and oshape[0] == total:
            self_extra, other_extra = len(oshape) - 1, 0
        elif len(oshape) == 1 and len(sshape) > 1 and oshape[0] == total:
            self_extra, other_extra = 0, len(sshape) - 1
        else:
            self_extra = other_extra = 0
        aligned_self = sshape + (1,) * self_extra
        aligned_other = oshape + (1,) * other_extra
        result_shape = numpy.broadcast_shapes(aligned_self, aligned_other)
        ndim = len(result_shape)

        if len(aligned_self) != ndim or result_shape[0] != total:
            # The tuples aren't the result's first axis, so the result can't
            # be split into the blocks: compute it on the whole arrays.
            whole = numpy.asanyarray(self).reshape(aligned_self)
            value = numpy.asanyarray(other).reshape(aligned_other)
            return apply(whole, value)

        cut = len(aligned_other) == ndim and aligned_other[0] == total and total > 1
        offsets = numpy.cumsum([0] + sizes)
        res = []
        for k, a in enumerate(self._arrays):
            if a is NoneArray:
                res.append(NoneArray)
                continue
            if cut and len(sizes) > 1:
                b = other[offsets[k]:offsets[k + 1]]
            else:
                b = other
            # Give both the result's number of dimensions, so that the block's
            # operator broadcasts as numpy does.
            if other_extra:
                b = b.reshape(tuple(b.shape) + (1,) * other_extra)
            if len(b.shape) < ndim:
                b = b.reshape((1,) * (ndim - len(b.shape)) + tuple(b.shape))
            if self_extra:
                a = numpy.asanyarray(_block_values(a))
                a = a.reshape(a.shape + (1,) * self_extra)
            res.append(apply(_with_mask_support(a, b), b))
        return finish(res)

    def _rbinop(self, other, op):
        """Used to implement numpy-style numerical operations such as __radd__,
        __rmul__, etc."""
        return self._binop(other, op, reverse=True)

    # Arithmetic (forward + reverse)
    def __add__(self, other):       return self._binop(other, operator.add)
    def __radd__(self, other):      return self._rbinop(other, operator.add)
    def __sub__(self, other):       return self._binop(other, operator.sub)
    def __rsub__(self, other):      return self._rbinop(other, operator.sub)
    def __mul__(self, other):       return self._binop(other, operator.mul)
    def __rmul__(self, other):      return self._rbinop(other, operator.mul)
    def __truediv__(self, other):   return self._binop(other, operator.truediv)
    def __rtruediv__(self, other):  return self._rbinop(other, operator.truediv)
    def __floordiv__(self, other):  return self._binop(other, operator.floordiv)
    def __rfloordiv__(self, other): return self._rbinop(other, operator.floordiv)
    def __mod__(self, other):       return self._binop(other, operator.mod)
    def __rmod__(self, other):      return self._rbinop(other, operator.mod)
    def __pow__(self, other):       return self._binop(other, operator.pow)
    def __rpow__(self, other):      return self._rbinop(other, operator.pow)
    def __lshift__(self, other):    return self._binop(other, operator.lshift)
    def __rlshift__(self, other):   return self._rbinop(other, operator.lshift)
    def __rshift__(self, other):    return self._binop(other, operator.rshift)
    def __rrshift__(self, other):   return self._rbinop(other, operator.rshift)
    def __and__(self, other):       return self._binop(other, operator.and_)
    def __rand__(self, other):      return self._rbinop(other, operator.and_)
    def __xor__(self, other):       return self._binop(other, operator.xor)
    def __rxor__(self, other):      return self._rbinop(other, operator.xor)
    def __or__(self, other):        return self._binop(other, operator.or_)
    def __ror__(self, other):       return self._rbinop(other, operator.or_)
    # The quotient and the remainder, built with the operators so that the
    # operands pair as in the other operators.
    def __divmod__(self, other):    return (self // other, self % other)
    def __rdivmod__(self, other):   return (other // self, other % self)

    # Comparison (forward only, matching metaclass)
    def __lt__(self, other):        return self._binop(other, operator.lt)
    def __le__(self, other):        return self._binop(other, operator.le)
    # An array is never None, so == and != with None give a bool
    # rather than comparing element by element.
    def __eq__(self, other):  return False if other is None else self._binop(other, operator.eq)
    def __ne__(self, other):  return True if other is None else self._binop(other, operator.ne)
    def __ge__(self, other):        return self._binop(other, operator.ge)
    def __gt__(self, other):        return self._binop(other, operator.gt)

    def _unop(self, ufunc):
        """Used to implement numpy-style unary operations such as __neg__,
        __abs__, etc. The ufunc is applied per block so the result stays
        partitioned."""
        res = [ufunc(a) if a is not NoneArray else NoneArray
               for a in self._arrays]
        result = VTKPartitionedArray(
            res, dataset=self.dataset, association=self.association)
        return _mark_per_block(result) if _is_per_block(self) else result

    # Unary
    def __neg__(self):              return self._unop(numpy.negative)
    def __invert__(self):           return self._unop(numpy.invert)
    def __pos__(self):              return self._unop(numpy.positive)
    def __abs__(self):              return self._unop(numpy.absolute)

    def __repr__(self):
        return (f"VTKPartitionedArray(shape={self.shape}, dtype={self.dtype}, "
                f"blocks={len(self.arrays)})")

    def __str__(self):
        return self.arrays.__str__()

    def nonzero(self):
        """Per-block indices of the non-zero elements; see numpy.nonzero()."""
        return numpy.nonzero(self)

    def astype(self, dtype):
        """Implements numpy array's as array method."""
        res = []
        if self is not NoneArray:
            for a in self.arrays:
                if a is NoneArray:
                    res.append(NoneArray)
                else:
                    res.append(a.astype(dtype))
        result = VTKPartitionedArray(
            res, dataset = self.dataset, association = self.association)
        return _mark_per_block(result) if _is_per_block(self) else result

    # ------------------------------------------------------------------
    # Properties
    # ------------------------------------------------------------------
    @property
    def dtype(self):
        """Return the dtype of the first non-NoneArray block."""
        for a in self.arrays:
            if a is not NoneArray:
                return _block_dtype(a)
        return None

    @property
    def ndim(self):
        """Return the number of dimensions."""
        return len(self.shape)

    @property
    def nbytes(self):
        """Return the total number of bytes consumed by all blocks."""
        total = 0
        for a in self._arrays:
            if a is not NoneArray:
                total += a.nbytes
        return total

    @property
    def T(self):
        """Return the transpose of the materialized array."""
        return self.__array__().T

    @property
    def range(self):
        """Return the (min, max) range across all blocks."""
        lo = None
        hi = None
        for a in self.arrays:
            if a is not NoneArray:
                a_min = numpy.min(a)
                a_max = numpy.max(a)
                if lo is None or a_min < lo:
                    lo = a_min
                if hi is None or a_max > hi:
                    hi = a_max
        if lo is None:
            return (0, 0)
        return (lo, hi)

    # ------------------------------------------------------------------
    # Reduction methods — delegate to numpy free functions which route
    # through __array_function__ overrides
    # ------------------------------------------------------------------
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

    # ------------------------------------------------------------------
    # Shape / layout methods — materialize via __array__()
    # ------------------------------------------------------------------
    def reshape(self, *args, **kwargs):
        return self.__array__().reshape(*args, **kwargs)

    def flatten(self, order='C'):
        return self.__array__().flatten(order=order)

    def ravel(self, order='C'):
        return self.__array__().ravel(order=order)

    def copy(self, order='C'):
        # Routed through numpy.copy() so that this agrees with the
        # numpy.copy() override and stays partitioned.
        return numpy.copy(self, order=order)

    def squeeze(self, axis=None):
        return self.__array__().squeeze(axis=axis)

    def transpose(self, *axes):
        return self.__array__().transpose(*axes)

    def tolist(self):
        return self.__array__().tolist()

    def clip(self, a_min=None, a_max=None, **kwargs):
        return numpy.clip(self, a_min, a_max, **kwargs)

    def round(self, decimals=0, **kwargs):
        return numpy.round(self, decimals=decimals, **kwargs)

    def sort(self, axis=0, **kwargs):
        return numpy.sort(self, axis=axis, **kwargs)

    def dot(self, other):
        # Routed through numpy.dot() so the block-wise override gets a
        # chance; the old form materialized self and then let numpy
        # materialize both operands again.
        return numpy.dot(self, other)

    @property
    def shape(self) -> Tuple[int, ...]:
        """Return a tuple representing the shape of the composite array."""
        if not self.arrays:
            return (0,)
        return numpy.shape(self)

    def __len__(self) -> int:
        """Return the total number of elements in the composite array."""
        return self.shape[0]

    def __bool__(self) -> bool:
        # VTK objects are always truthy.  Without this, Python falls back to
        # __len__ and treats empty arrays as falsy, breaking code that uses
        # ``if array:`` to test for a non-None reference.
        return True

    def __contains__(self, item) -> bool:
        """Check if the item exists in any of the non-null sub-arrays."""
        return any(item in array for array in self.arrays if array is not NoneArray)

    def __reversed__(self) -> Generator[numpy.ndarray, None, None]:
        """Iterate over all subarrays in the composite array in backward order."""
        for array in reversed(self.arrays):
            if array is not NoneArray:
                for subarray in reversed(array):
                    yield subarray

    def __iter__(self) -> Generator[numpy.ndarray, None, None]:
        """Iterate over all subarrays in the composite array in forward order."""
        for array in self.arrays:
            if array is not NoneArray:
                for subarray in array:
                    yield subarray

    def to_numpy(self, dtype=None) -> numpy.ndarray:
        """Materialize all blocks into a single numpy ndarray."""
        return self.__array__(dtype=dtype)

    def __array__(self, dtype=None, copy=None) -> numpy.ndarray:
        """Convert the composite array into a single NumPy array."""
        if copy is False:
            raise RuntimeError("VTKPartitionedArray must create a copy to be converted into a Numpy array.")
        blocks = [numpy.atleast_1d(numpy.asarray(a)) for a in self.arrays
                  if a is not NoneArray]
        if not blocks:
            # No block holds data. Report an empty array rather than letting
            # numpy.concatenate() raise on an empty sequence.
            return numpy.empty((0,), dtype=numpy.float64 if dtype is None else dtype)
        return numpy.concatenate(blocks, axis=0, dtype=dtype)

    def __array_function__(self, func, types, args, kwargs):
        """Implements Numpy dispatch mechanism. Functions registered in
        PARTITIONED_OVERRIDE are captured here and handled block by block.
        Everything else falls back to materializing the blocks into a single
        contiguous array and re-calling the numpy function. See:
        https://numpy.org/doc/stable/user/basics.interoperability.html#the-array-function-protocol"""

        if func in PARTITIONED_OVERRIDE:
            return PARTITIONED_OVERRIDE[func](*args, **kwargs)

        warnings.warn(
            f"numpy.{func.__name__}() is not optimized for "
            f"VTKPartitionedArray; all blocks will be materialized "
            f"into a single array.",
            stacklevel=2,
        )

        def convert(arg):
            if isinstance(arg, VTKPartitionedArray):
                return numpy.asarray(arg)
            elif isinstance(arg, (list, tuple)):
                return type(arg)(convert(a) for a in arg)
            return arg

        new_args = tuple(convert(arg) for arg in args)
        new_kwargs = {key: convert(val) for key, val in kwargs.items()}
        return func(*new_args, **new_kwargs)

    def __array_ufunc__(self, ufunc, method, *inputs, **kwargs):
        """Handles Numpy functions calls that takes a fixed number of specific inputs and outputs."""
        # Returning NotImplemented (rather than raising) lets numpy report the
        # unsupported combination itself, as the other VTK array wrappers do.
        if method != '__call__':
            return NotImplemented

        if kwargs.get('out', None) is not None:
            # A caller-supplied output buffer would have to be split across
            # the blocks; forwarding it as-is would corrupt the result.
            return NotImplemented

        def whole(input_):
            return numpy.asanyarray(input_) if isinstance(input_, type(self)) else input_

        if ufunc.signature is not None:
            # Generalized ufuncs, such as matmul, combine values across the
            # arrays: use the whole arrays.
            return ufunc(*(whole(i) for i in inputs),
                         **{k: whole(v) for k, v in kwargs.items()})

        num_chunks = len(self.arrays)
        partition_sizes = [_block_len(sub) for sub in self.arrays]
        total_size = _builtin_sum(partition_sizes) if partition_sizes else 0
        offsets = numpy.cumsum([0] + partition_sizes)
        inputs = tuple(_as_operand(i) for i in inputs)

        # numpy broadcasts the whole arrays. Working block by block gives its
        # result only when the tuples are the result's first axis.
        def whole_shape(input_):
            if isinstance(input_, type(self)):
                return input_.shape
            shp = getattr(input_, "shape", None)
            return tuple(shp) if shp is not None else numpy.shape(input_)

        # Per-block results pair block by block, with any operand that isn't
        # partitioned going whole to every block. The result holds per-block
        # results if all the partitioned inputs do.
        partitioned = [i for i in inputs if isinstance(i, type(self))]
        per_block = _builtin_any(_per_block_results(self, i) for i in partitioned)
        result_shape = None
        if not per_block:
            result_shape = numpy.broadcast_shapes(*(whole_shape(i) for i in inputs))
            if not result_shape or result_shape[0] != total_size or _builtin_any(
                    isinstance(i, type(self)) and i.ndim != len(result_shape) for i in inputs):
                return ufunc(*(whole(i) for i in inputs),
                             **{k: whole(v) for k, v in kwargs.items()})

        # Split inputs arguments to each chunk
        # Basically, this returns a 2D array where the first dimension represents each chunk of the
        # composite array and the second dimension represents the data associated for each chunk
        def process_input(input_):
            if isinstance(input_, type(self)):
                if _same_blocks(self, input_) or _per_block_results(self, input_):
                    return input_.arrays
                # Partitioned differently: line its tuples up with the blocks.
                input_ = numpy.asanyarray(input_)
            if numpy.isscalar(input_):
                return [input_] * num_chunks
            shp = whole_shape(input_)
            # Cut an array at the block boundaries only where numpy pairs it
            # with the tuples; any other array goes whole to every block.
            if (result_shape is not None and num_chunks > 1
                    and len(shp) == len(result_shape) and shp[0] == total_size):
                if isinstance(input_, (list, tuple)):
                    input_ = numpy.asarray(input_)
                return [input_[offsets[k]:offsets[k + 1]] for k in range(num_chunks)]
            return [input_] * num_chunks

        splitted_inputs = [process_input(input_) for input_ in inputs]
        # A where= mask with one entry per tuple is cut like the inputs.
        where = kwargs.get('where', True)
        splitted_where = (None if numpy.isscalar(where)
                          else process_input(_as_operand(where)))

        if per_block:
            # A where= mask is paired like an input, as numpy broadcasts it.
            def apply(*group):
                if splitted_where is None:
                    return ufunc(*group, **kwargs)
                return ufunc(*group[:-1], **dict(kwargs, where=group[-1]))
            blocks = splitted_inputs + ([] if splitted_where is None else [splitted_where])
            result = self.__class__(_pair_per_block(blocks, apply),
                                    dataset=self.dataset, association=self.association)
            if _builtin_all(_is_per_block(i) for i in partitioned):
                _mark_per_block(result)
            return result

        results = []
        for i in range(num_chunks):
            arg0 = splitted_inputs[0][i]
            args = [lst[i] for lst in splitted_inputs[1:]]
            if arg0 is NoneArray or (args and args[0] is NoneArray):
                results.append(NoneArray)
                continue
            block_kwargs = kwargs
            if splitted_where is not None:
                block_kwargs = dict(kwargs, where=splitted_where[i])
            arg0 = _with_mask_support(arg0, next(
                (a for a in args if isinstance(a, numpy.ma.MaskedArray)), None))
            result = ufunc(arg0, *args, **block_kwargs)
            results.append(result)

        if ufunc.nout > 1:
            # One partitioned array per output, as numpy gives one array per
            # output (divmod gives quotients and remainders).
            return tuple(
                self.__class__([NoneArray if r is NoneArray else r[k] for r in results],
                               dataset=self.dataset, association=self.association)
                for k in range(ufunc.nout))
        return self.__class__(results, dataset=self.dataset, association=self.association)


# ---------------------------------------------------------------------------
# Numpy __array_function__ overrides
# ---------------------------------------------------------------------------
# All the functions below are registered in PARTITIONED_OVERRIDE so that
# ``numpy.sum(composite)``, ``numpy.max(composite)``, etc. are dispatched
# correctly.  They use deferred imports to avoid circular dependencies
# with algorithms.py / numpy_algorithms.py.
# ---------------------------------------------------------------------------

@_override_numpy(numpy.bitwise_or)
def bitwise_or(array1, array2):
    """Implements element by element or (bitwise, | in C/C++) operation.
    If one of the arrays is a NoneArray, this will return the array
    that is not NoneArray, treating NoneArray as 0 in the or operation."""
    if type(array1) == VTKPartitionedArray and type(array2) == VTKPartitionedArray:
        res = []
        for a1, a2 in zip(array1.arrays, array2.arrays):
            l = reshape_append_ones(a1, a2)
            res.append(bitwise_or(l[0], l[1]))
        return VTKPartitionedArray(res, dataset = array1.dataset)
    elif type(array1) == VTKPartitionedArray:
        res = []
        for a in array1.arrays :
            l = reshape_append_ones(a, array2)
            res.append(bitwise_or(l[0], l[1]))
        return VTKPartitionedArray(res, dataset = array1.dataset)
    elif array1 is NoneArray:
        return array2
    elif array2 is NoneArray:
        return array1
    else:
        l = reshape_append_ones(array1, array2)
        return numpy.bitwise_or(l[0], l[1])

def _as_numpy_would(result, func, array, axis):
    """Give a reduction *result* the dtype numpy's *func* would give.

    util.functions reduces in float64, a fixed type for its MPI path, but
    numpy.sum() of a float32 array is float32. The dtype comes from calling
    *func* on one tuple of *array*'s dtype, so numpy decides it, including
    how it widens integers on this platform. Only plain numpy results are
    converted; a per-block result along axis 1 is left as it is.
    """
    if not isinstance(result, (numpy.ndarray, numpy.generic)):
        return result
    sample = numpy.zeros((1,) + tuple(array.shape[1:]), dtype=array.dtype)
    try:
        dtype = numpy.asarray(func(sample, axis=axis)).dtype
    except (ValueError, TypeError):  # numpy's AxisError is a ValueError
        return result
    return numpy.asarray(result).astype(dtype)[()]

def _weight_blocks(blocks, masks, weights):
    """Align partitioned, concatenated, or repeated per-block tuple weights."""
    from ..util.functions import _apply_ghost_masks
    if isinstance(weights, VTKPartitionedArray):
        if [_block_len(a) for a in blocks] != [_block_len(w) for w in weights.arrays]:
            raise ValueError("weights must have the same tuple counts as the data")
        parts = weights.arrays
    elif weights is None or numpy.ndim(weights) == 0:
        return [weights] * len(blocks)
    else:
        weights = numpy.asarray(weights)
        lengths = [_block_len(a) for a in blocks]
        if len(weights) == _builtin_sum(lengths):
            parts = numpy.split(weights, numpy.cumsum(lengths)[:-1])
        else:
            parts = [weights] * len(blocks)
    return _apply_ghost_masks(parts, masks)


def _owned_blocks(array, generate=True, weights=None):
    from ..util.functions import _ghost_masks, _apply_ghost_masks
    blocks, masks = _ghost_masks(array, None, generate)
    return _apply_ghost_masks(blocks, masks), _weight_blocks(blocks, masks, weights)


def _concatenate_blocks(blocks):
    parts = [numpy.asarray(_block_values(a)) for a in blocks if a is not NoneArray]
    return numpy.concatenate(parts) if parts else numpy.empty(0)


def _over_owned(func, generate, blockwise=None):
    """Preserve the blockwise fast path. NumPy handles tuple axes, order
    statistics and tuple-aligned optional arguments on the owned values."""
    import inspect
    signature = inspect.signature(func)
    first = next(iter(signature.parameters))

    def override(*args, **kwargs):
        bound = signature.bind(*args, **kwargs)
        options = bound.arguments
        array = options[first]
        if not isinstance(array, VTKPartitionedArray):
            return func(*bound.args, **bound.kwargs)
        axis = options.get('axis')
        axes = axis if isinstance(axis, tuple) else (axis,)
        over_tuples = axis is None or 0 in axes or -array.ndim in axes
        if blockwise is not None:
            if axis is not None and not isinstance(axis, tuple) and axis < 0:
                if axis >= -array.ndim:
                    options['axis'] = axis + array.ndim
            if not over_tuples or (not isinstance(axis, tuple)
                                   and options.keys() <= {first, 'axis'}):
                return blockwise(*bound.args, **bound.kwargs)
        if over_tuples:
            from ..util.functions import _ghost_masks, _apply_ghost_masks
            blocks, masks = _ghost_masks(array, None, generate)
            if options.get('weights') is not None:
                weights = _weight_blocks(blocks, masks, options['weights'])
                options['weights'] = _concatenate_blocks(
                    [w for a, w in zip(blocks, weights) if a is not NoneArray])
            if 'where' in options and numpy.ndim(options['where']) > 0:
                where = numpy.broadcast_to(options['where'], array.shape)
                sizes = [_block_len(a) for a in blocks]
                parts = numpy.split(where, numpy.cumsum(sizes)[:-1])
                options['where'] = _concatenate_blocks(_apply_ghost_masks(parts, masks))
            options[first] = _concatenate_blocks(_apply_ghost_masks(blocks, masks))
        else:
            options[first] = numpy.asarray(array)
        return func(*bound.args, **bound.kwargs)
    override.__name__ = func.__name__
    override.__doc__ = func.__doc__ if blockwise is None else blockwise.__doc__
    return _override_numpy(func)(override)


def _block_reduction(func, generate=True):
    def register(blockwise):
        return _over_owned(func, generate, blockwise)
    return register


@_block_reduction(numpy.sum)
def sum(array, axis=None, **kwargs):
    """Local (non-parallel) sum dispatched from numpy.sum()."""
    from ..util.functions import sum as _sum
    return _as_numpy_would(
        _sum(array, axis=axis, controller=False), numpy.sum, array, axis)

@_block_reduction(numpy.max, generate=False)
def max(array, axis=None, **kwargs):
    """Local (non-parallel) max dispatched from numpy.max()."""
    from ..util.functions import max as _max
    return _as_numpy_would(
        _max(array, axis=axis, controller=False), numpy.max, array, axis)

@_block_reduction(numpy.min, generate=False)
def min(array, axis=None, **kwargs):
    """Local (non-parallel) min dispatched from numpy.min()."""
    from ..util.functions import min as _min
    return _as_numpy_would(
        _min(array, axis=axis, controller=False), numpy.min, array, axis)

@_block_reduction(numpy.all, generate=False)
def all(array, axis=None, **kwargs):
    """Local (non-parallel) all dispatched from numpy.all()."""
    from ..util.functions import all as _all
    return _as_numpy_would(
        _all(array, axis=axis, controller=False), numpy.all, array, axis)

@_block_reduction(numpy.mean)
def mean(array, axis=None, **kwargs):
    """Local (non-parallel) mean dispatched from numpy.mean()."""
    from ..util.functions import mean as _mean
    return _as_numpy_would(
        _mean(array, axis=axis, controller=False), numpy.mean, array, axis)

@_block_reduction(numpy.var)
def var(array, axis=None, **kwargs):
    """Local (non-parallel) var dispatched from numpy.var()."""
    from ..util.functions import var as _var
    return _as_numpy_would(
        _var(array, axis=axis, controller=False), numpy.var, array, axis)

@_block_reduction(numpy.std)
def std(array, axis=None, **kwargs):
    """Local (non-parallel) std dispatched from numpy.std()."""
    from ..util.functions import std as _std
    return _as_numpy_would(
        _std(array, axis=axis, controller=False), numpy.std, array, axis)

@_override_numpy(numpy.shape)
def shape(array):
    "Returns the shape (dimensions) of an array."
    if type(array) == VTKPartitionedArray:
        shp = None
        for a in array.arrays:
            if a is not NoneArray:
                # A scalar block counts as one element.
                tmp = _block_shape(a) or (1,)
                if shp is None:
                    shp = list(tmp)
                else:
                    if (len(shp) != len(tmp)):
                        raise ValueError("Expected arrays of same shape")
                    shp[0] += tmp[0]
                    for idx in range(1,len(tmp)):
                        if shp[idx] != tmp[idx]:
                            raise ValueError("Expected arrays of same shape")
        if shp is None:
            # Every block is a NoneArray; report the same shape as an
            # empty composite array rather than failing on tuple(None).
            return (0,)
        return tuple(shp)
    elif array is NoneArray:
        return ()
    else:
        return numpy.shape(array)

@_override_numpy(numpy.flatnonzero)
def flatnonzero(array):
    """
    Return indices that are non-zero in the flattened version of the input array.
    """
    if array is NoneArray:
        return NoneArray
    elif type(array) == VTKPartitionedArray:
        res = []
        offset = 0
        for arr in array.arrays:
            if arr is NoneArray:
                res.append(NoneArray)
            else:
                res.append(numpy.flatnonzero(arr) + offset)
                offset += arr.size
        return VTKPartitionedArray(res, dataset = array.dataset)
    else:
        return numpy.flatnonzero(array)

def _like_VTKPartitionedArray(array, kind, dtype=None, value=None):
    """Helper to construct like-structured VTKPartitionedArray."""
    arrays = []
    for arr in array.arrays:
        if arr is NoneArray:
            arrays.append(NoneArray)
            continue

        new_dtype = dtype if dtype is not None else arr.dtype

        if kind == "full":
            arrays.append(numpy.full(arr.shape, value, dtype=new_dtype))
        else:
            arrays.append(numpy.empty(arr.shape, dtype=new_dtype))

    return VTKPartitionedArray(arrays, dataset=array.dataset, association=array.association)

def _argreduce_VTKPartitionedArray(array, axis, reducer, argreducer):
    """Block-wise argmin/argmax without materializing the whole array.

    Each block contributes its own extreme value and local index; the best
    one wins and its index is shifted by the block's offset. Ties keep the
    first occurrence, matching numpy, because blocks are visited in order
    and the comparison is strict. Returns None when there is nothing to
    reduce so the caller can defer to numpy for the usual error."""
    best_idx = None
    best_val = None
    offset = 0
    for a in array.arrays:
        if a is NoneArray:
            continue
        block = numpy.asarray(a)
        if block.size == 0:
            continue
        local_idx = argreducer(block, axis=axis)
        local_val = reducer(block, axis=axis)
        if best_idx is None:
            best_idx = local_idx + offset
            best_val = local_val
        else:
            if reducer is numpy.min:
                better = local_val < best_val
            else:
                better = local_val > best_val
            best_idx = numpy.where(better, local_idx + offset, best_idx)
            best_val = numpy.where(better, local_val, best_val)
        offset += block.size if axis is None else block.shape[0]
    if best_idx is not None and numpy.ndim(best_idx) == 0:
        # numpy.where() turns scalars into 0-d arrays; hand back a scalar.
        best_idx = numpy.asarray(best_idx)[()]
    return best_idx


def _cumulative_VTKPartitionedArray(array, axis, scan, combine, identity,
                                    **kwargs):
    """Block-wise cumulative scan, carrying the running total across blocks.

    ``scan`` is numpy.cumsum or numpy.cumprod, ``combine`` folds the carry
    into a block's result, and ``identity`` seeds the carry."""
    if axis == 0:
        # Same shape as the input, so the result stays partitioned.
        res = []
        carry = identity
        for a in array.arrays:
            if a is NoneArray:
                res.append(NoneArray)
                continue
            block = combine(scan(numpy.asarray(a), axis=0, **kwargs), carry)
            if block.shape[0]:
                carry = block[-1]
            res.append(block)
        return VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)

    # axis is None: numpy flattens, so the result is one contiguous array.
    # Fill it block by block so the input is never copied as a whole.
    out = None
    pos = 0
    carry = identity
    for a in array.arrays:
        if a is NoneArray:
            continue
        flat = numpy.asarray(a).ravel()
        if flat.size == 0:
            continue
        scanned = combine(scan(flat, **kwargs), carry)
        if out is None:
            out = numpy.empty(array.size, dtype=scanned.dtype)
        out[pos:pos + scanned.size] = scanned
        carry = scanned[-1]
        pos += scanned.size
    if out is None:
        return scan(numpy.asarray(array), **kwargs)
    return out[:pos]


@_override_numpy(numpy.zeros_like)
def zeros_like(array, dtype=None):
    """Create a new VTKPartitionedArray filled with 0 of the same shape as array."""
    return _like_VTKPartitionedArray(array, "full", dtype, 0)

@_override_numpy(numpy.ones_like)
def ones_like(array, dtype=None):
    """Create a new VTKPartitionedArray filled with 1 of the same shape as array."""
    return _like_VTKPartitionedArray(array, "full", dtype, 1)

@_override_numpy(numpy.empty_like)
def empty_like(array, dtype=None):
    """Create a new uninitialized VTKPartitionedArray of the same shape as array."""
    return _like_VTKPartitionedArray(array, "empty", dtype)

@_override_numpy(numpy.nonzero)
def nonzero(array):
    """Return the indices of the non-zero elements of the input array.

    Like numpy, returns a tuple with one array of indices per dimension.
    Each is a VTKPartitionedArray whose blocks hold the indices local to the
    corresponding block of *array*, so ``array[nonzero(array)]`` selects
    block by block.
    """
    if not isinstance(array, VTKPartitionedArray):
        return numpy.nonzero(array)

    def values(block):
        # Keep ndarray subclasses: a masked array's nonzero() leaves out
        # its masked values. A scalar block is one element.
        if isinstance(block, numpy.ndarray):
            return numpy.atleast_1d(block)
        return numpy.asarray(_block_values(block))

    per_block = [None if a is NoneArray else numpy.nonzero(values(a))
                 for a in array.arrays]
    ndim = next((len(r) for r in per_block if r is not None), 1)
    if _builtin_all(r is None for r in per_block):
        # No block holds data: empty integer indices, as numpy gives.
        empty = numpy.empty(0, dtype=numpy.intp)
        return (VTKPartitionedArray([empty] * _builtin_max(1, len(per_block)),
                                    dataset=array.dataset),)
    return tuple(
        VTKPartitionedArray(
            [NoneArray if r is None else r[d] for r in per_block],
            dataset=array.dataset)
        for d in range(ndim))

@_override_numpy(numpy.where)
def where(condition, *args):
    """``where(condition)`` is ``nonzero(condition)``: per dimension, a
    VTKPartitionedArray of indices local to each block.

    ``where(condition, x, y)`` chooses from *x* and *y* block by block and
    returns a VTKPartitionedArray. *x* and *y* can be partitioned arrays
    with the same blocks, arrays with one entry per tuple of *condition*,
    or anything that broadcasts, such as scalars.

    For example:

    >>> a = mb.point_data["a"]          # two blocks
    >>> numpy.where(a > 12)             # (VTKPartitionedArray of indices,)
    >>> a[numpy.where(a > 12)]          # the values above 12, block by block
    >>> numpy.where(a > 12, a, 0)       # a with the values <= 12 set to 0
    """
    if not args:
        return nonzero(condition)
    if len(args) != 2:
        raise TypeError("where() takes 1 or 3 arguments")
    operands = (condition,) + args
    reference = next(v for v in operands if isinstance(v, VTKPartitionedArray))
    sizes = [_block_len(a) for a in reference.arrays]
    total = _builtin_sum(sizes)
    # numpy's result shape for the whole arrays. Working block by block
    # gives it only when the blocks' tuples are the result's first axis.
    result_shape = numpy.broadcast_shapes(*(numpy.shape(v) for v in operands))
    ndim = len(result_shape)

    def same_blocks(v):
        return (len(v.arrays) == len(sizes)
                and [_block_len(a) for a in v.arrays] == sizes)

    blockwise = ndim > 0 and result_shape[0] == total and _builtin_all(
        v.ndim == ndim for v in operands if isinstance(v, VTKPartitionedArray))
    if not blockwise:
        # For example a 1-D condition choosing columns of a 2-D array.
        return numpy.where(*(numpy.asarray(v) if isinstance(v, VTKPartitionedArray) else v
                             for v in operands))

    # Choose numpy's result dtype for the whole x and y, so that one block
    # doesn't narrow a value that another block's dtype would hold.
    dtypes = [d for d in map(_operand_dtype, args) if d is not None]
    dtype = numpy.result_type(*dtypes) if dtypes else None

    def cast(v):
        if dtype is None or getattr(v, "dtype", dtype) == dtype:
            return v
        return numpy.asarray(v).astype(dtype)

    pieces = []
    for v in operands:
        if isinstance(v, VTKPartitionedArray) and same_blocks(v):
            pieces.append(v.arrays)
            continue
        if isinstance(v, VTKPartitionedArray):
            # Partitioned differently: line its tuples up with the blocks.
            v = numpy.asarray(v)
        if numpy.ndim(v) == ndim and numpy.shape(v)[0] == total and total > 1:
            v = numpy.asarray(v)
            offsets = numpy.cumsum([0] + sizes)
            pieces.append([v[offsets[k]:offsets[k + 1]] for k in range(len(sizes))])
        else:
            # Broadcasts the same way for every tuple, such as a scalar.
            pieces.append([v] * len(sizes))
    res = []
    for c, x, y in zip(*pieces):
        if _builtin_any(v is NoneArray for v in (c, x, y)):
            res.append(NoneArray)
        else:
            res.append(numpy.where(c, cast(x), cast(y)))
    return VTKPartitionedArray(
        res, dataset=reference.dataset, association=reference.association)

@_override_numpy(numpy.isin)
def isin(array, *args):
    "Test whether each element of a 1-D array is also present in a second array."
    from ..util.functions import apply_ufunc
    return apply_ufunc(numpy.isin, array, args)

@_block_reduction(numpy.any, generate=False)
def any(array, axis=None, **kwargs):
    """Local (non-parallel) any dispatched from numpy.any()."""
    if type(array) == VTKPartitionedArray:
        if axis is None or axis == 0:
            blocks, _ = _owned_blocks(array, generate=False)
        if axis is None:
            return _builtin_any(
                numpy.any(a) for a in blocks if a is not NoneArray)
        if axis == 0:
            results = [numpy.any(a, axis=0, **kwargs)
                       for a in blocks if a is not NoneArray]
            if not results:
                return numpy.array([], dtype=bool)
            combined = results[0]
            for r in results[1:]:
                combined = numpy.logical_or(combined, r)
            return combined
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.any(a, axis=axis, **kwargs))
            else:
                res.append(NoneArray)
        return VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)
    return numpy.any(array, axis=axis, **kwargs)

@_block_reduction(numpy.prod)
def prod(array, axis=None, **kwargs):
    """Local (non-parallel) prod dispatched from numpy.prod()."""
    if type(array) == VTKPartitionedArray:
        if axis is None or axis == 0:
            blocks, _ = _owned_blocks(array)
            results = [numpy.prod(a, axis=axis, **kwargs)
                       for a in blocks if a is not NoneArray]
            if not results:
                return numpy.intp(1)
            combined = results[0]
            for r in results[1:]:
                combined = combined * r
            return combined
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.prod(a, axis=axis, **kwargs))
            else:
                res.append(NoneArray)
        return VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)
    return numpy.prod(array, axis=axis, **kwargs)

@_override_numpy(numpy.round)
def round_(array, decimals=0, **kwargs):
    """Per-block round dispatched from numpy.round()."""
    if type(array) == VTKPartitionedArray:
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.round(a, decimals=decimals, **kwargs))
            else:
                res.append(NoneArray)
        return VTKPartitionedArray(res, dataset=array.dataset, association=array.association)
    return numpy.round(array, decimals=decimals, **kwargs)

@_override_numpy(numpy.clip)
def clip(array, a_min=None, a_max=None, **kwargs):
    """Per-block clip dispatched from numpy.clip()."""
    if type(array) == VTKPartitionedArray:
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.clip(a, a_min, a_max, **kwargs))
            else:
                res.append(NoneArray)
        return VTKPartitionedArray(res, dataset=array.dataset, association=array.association)
    return numpy.clip(array, a_min, a_max, **kwargs)

@_override_numpy(numpy.sort)
def sort(array, axis=0, **kwargs):
    """Sort dispatched from numpy.sort(). Per-block for axis != 0."""
    if type(array) == VTKPartitionedArray:
        if axis is not None and axis != 0:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.sort(a, axis=axis, **kwargs))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(
                res, dataset=array.dataset, association=array.association)
        return numpy.sort(numpy.asarray(array), axis=axis, **kwargs)
    return numpy.sort(array, axis=axis, **kwargs)

@_override_numpy(numpy.argmin)
def argmin(array, axis=None, **kwargs):
    """argmin dispatched from numpy.argmin(). Computed block by block."""
    if type(array) == VTKPartitionedArray:
        if axis is not None and axis != 0:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.argmin(a, axis=axis, **kwargs))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(
                res, dataset=array.dataset, association=array.association)
        result = _argreduce_VTKPartitionedArray(
            array, axis, numpy.min, numpy.argmin)
        if result is not None:
            return result
        # Nothing to reduce; let numpy raise the error it normally would.
        return numpy.argmin(numpy.asarray(array), axis=axis, **kwargs)
    return numpy.argmin(array, axis=axis, **kwargs)

@_override_numpy(numpy.argmax)
def argmax(array, axis=None, **kwargs):
    """argmax dispatched from numpy.argmax(). Computed block by block."""
    if type(array) == VTKPartitionedArray:
        if axis is not None and axis != 0:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.argmax(a, axis=axis, **kwargs))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(
                res, dataset=array.dataset, association=array.association)
        result = _argreduce_VTKPartitionedArray(
            array, axis, numpy.max, numpy.argmax)
        if result is not None:
            return result
        # Nothing to reduce; let numpy raise the error it normally would.
        return numpy.argmax(numpy.asarray(array), axis=axis, **kwargs)
    return numpy.argmax(array, axis=axis, **kwargs)

@_override_numpy(numpy.cumsum)
def cumsum(array, axis=None, **kwargs):
    """cumsum dispatched from numpy.cumsum(). Computed block by block.

    With axis=0 the result has the same shape as the input and stays
    partitioned; with axis=None numpy flattens, so a single array is
    returned, but it is still filled one block at a time."""
    if type(array) == VTKPartitionedArray:
        if axis is not None and axis != 0:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.cumsum(a, axis=axis, **kwargs))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(
                res, dataset=array.dataset, association=array.association)
        return _cumulative_VTKPartitionedArray(
            array, axis, numpy.cumsum, operator.add, 0, **kwargs)
    return numpy.cumsum(array, axis=axis, **kwargs)

@_override_numpy(numpy.cumprod)
def cumprod(array, axis=None, **kwargs):
    """cumprod dispatched from numpy.cumprod(). Computed block by block.

    With axis=0 the result has the same shape as the input and stays
    partitioned; with axis=None numpy flattens, so a single array is
    returned, but it is still filled one block at a time."""
    if type(array) == VTKPartitionedArray:
        if axis is not None and axis != 0:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.cumprod(a, axis=axis, **kwargs))
                else:
                    res.append(NoneArray)
            return VTKPartitionedArray(
                res, dataset=array.dataset, association=array.association)
        return _cumulative_VTKPartitionedArray(
            array, axis, numpy.cumprod, operator.mul, 1, **kwargs)
    return numpy.cumprod(array, axis=axis, **kwargs)

@_override_numpy(numpy.dot)
def dot(a, b, **kwargs):
    """Dot product, computed block by block when the operands line up.

    Two partitioned arrays with matching 1-D blocks reduce to a sum of
    per-block dot products. A partitioned array of tuples against a plain
    array reduces to one dot product per block, and the result stays
    partitioned. Anything else materializes once."""
    if type(a) == VTKPartitionedArray and type(b) == VTKPartitionedArray:
        blocks_a = [x for x in a.arrays if x is not NoneArray]
        blocks_b = [y for y in b.arrays if y is not NoneArray]
        if (blocks_a and len(blocks_a) == len(blocks_b) and
                _builtin_all(x.ndim == 1 and x.shape == y.shape
                             for x, y in zip(blocks_a, blocks_b))):
            total = None
            for x, y in zip(blocks_a, blocks_b):
                part = numpy.dot(numpy.asarray(x), numpy.asarray(y))
                total = part if total is None else total + part
            return total
    elif type(a) == VTKPartitionedArray:
        second = numpy.asarray(b)
        blocks = [x for x in a.arrays if x is not NoneArray]
        if (blocks and second.ndim >= 1 and
                _builtin_all(x.ndim == 2 and x.shape[1] == second.shape[0]
                             for x in blocks)):
            res = [NoneArray if x is NoneArray
                   else numpy.dot(numpy.asarray(x), second)
                   for x in a.arrays]
            return VTKPartitionedArray(
                res, dataset=a.dataset, association=a.association)

    first = numpy.asarray(a) if type(a) == VTKPartitionedArray else a
    second = numpy.asarray(b) if type(b) == VTKPartitionedArray else b
    return numpy.dot(first, second, **kwargs)

@_override_numpy(numpy.linalg.norm)
def norm(array, ord=None, axis=None, keepdims=False):
    """Vector norm. The default 2-norm over every element is the sum of
    the per-block sums of squares, so no block leaves its own memory.
    Other norms and axis arguments materialize once."""
    if (type(array) == VTKPartitionedArray and ord is None and axis is None
            and not keepdims):
        total = None
        for a in array.arrays:
            if a is NoneArray:
                continue
            flat = numpy.asarray(a).ravel()
            if flat.size == 0:
                continue
            if numpy.issubdtype(flat.dtype, numpy.complexfloating):
                total = None
                break
            part = numpy.dot(flat, flat)
            total = part if total is None else total + part
        if total is not None:
            return numpy.sqrt(total)
    if type(array) == VTKPartitionedArray:
        array = numpy.asarray(array)
    return numpy.linalg.norm(array, ord=ord, axis=axis, keepdims=keepdims)

@_override_numpy(numpy.unique)
def unique(array, **kwargs):
    """unique dispatched from numpy.unique()."""
    if type(array) == VTKPartitionedArray:
        return numpy.unique(numpy.asarray(array), **kwargs)
    return numpy.unique(array, **kwargs)

@_override_numpy(numpy.concatenate)
def concatenate(arrays, axis=0, **kwargs):
    """Concatenate all blocks of composite arrays into a flat array."""
    if isinstance(arrays, (list, tuple)) and \
       _builtin_any(type(a) == VTKPartitionedArray for a in arrays):
        all_parts = []
        for a in arrays:
            if type(a) == VTKPartitionedArray:
                for sub in a.arrays:
                    if sub is not NoneArray:
                        all_parts.append(numpy.asarray(sub))
            else:
                all_parts.append(numpy.asarray(a))
        if not all_parts:
            return numpy.array([])
        return numpy.concatenate(all_parts, axis=axis, **kwargs)
    return numpy.concatenate(arrays, axis=axis, **kwargs)

@_override_numpy(numpy.expand_dims)
def expand_dims(array1, val2):
    """Insert a new dimension, corresponding to a given
    position in the array shape. In VTK, this function's main use is to
    enable an operator to work on a vector and a scalar field. For example,
    say you want to divide each component of a vector by the magnitude of
    that vector. You might try this:

    >>> v
    VTKArray([[ 1.,  1.,  1.],
           [ 1.,  1.,  1.],
           [ 1.,  1.,  1.],
           [ 1.,  1.,  1.],
           [ 1.,  1.,  1.]])
    >>> algs.mag(v)
    VTKArray([ 1.73205081,  1.73205081,  1.73205081,  1.73205081,  1.73205081])
    >>> v / algs.mag(v)
    Traceback (most recent call last):
      File "<stdin>", line 1, in <module>
    ValueError: operands could not be broadcast together with shapes (5,3) (5)

    The division operator does not know how to map a scalar to a vector
    due to a mismatch in dimensions. This can be solved by making the
    scalar a vector of 1 component (increasing its dimension to 2) as follows:

    >>> v / np.expand_dims(algs.mag(v), 1)
    VTKArray([[ 0.57735027,  0.57735027,  0.57735027],
           [ 0.57735027,  0.57735027,  0.57735027],
           [ 0.57735027,  0.57735027,  0.57735027],
           [ 0.57735027,  0.57735027,  0.57735027],
           [ 0.57735027,  0.57735027,  0.57735027]])"""
    from ..util.functions import apply_dfunc
    return apply_dfunc(numpy.expand_dims, array1, val2)

@_block_reduction(numpy.count_nonzero)
def count_nonzero(array, axis=None, **kwargs):
    """Per-block count_nonzero, results summed."""
    if type(array) == VTKPartitionedArray:
        if axis is None or axis == 0:
            blocks, _ = _owned_blocks(array)
            results = [numpy.count_nonzero(a, axis=axis, **kwargs)
                       for a in blocks if a is not NoneArray]
            if not results:
                return numpy.intp(0)
            combined = results[0]
            for r in results[1:]:
                combined = combined + r
            return combined
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.count_nonzero(a, axis=axis, **kwargs))
            else:
                res.append(NoneArray)
        return VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)
    return numpy.count_nonzero(array, axis=axis, **kwargs)

@_override_numpy(numpy.full_like)
def full_like(array, fill_value, dtype=None, **kwargs):
    """Per-block full_like."""
    if type(array) == VTKPartitionedArray:
        return _like_VTKPartitionedArray(array, "full", dtype, fill_value)
    return numpy.full_like(array, fill_value, dtype=dtype, **kwargs)

@_override_numpy(numpy.copy)
def copy(array, **kwargs):
    """Per-block copy."""
    if type(array) == VTKPartitionedArray:
        res = []
        for a in array.arrays:
            if a is not NoneArray:
                res.append(numpy.copy(a, **kwargs))
            else:
                res.append(NoneArray)
        result = VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)
        return _mark_per_block(result) if _is_per_block(array) else result
    return numpy.copy(array, **kwargs)

@_block_reduction(numpy.average)
def average(array, axis=None, weights=None, **kwargs):
    """Per-block weighted average."""
    if type(array) == VTKPartitionedArray:
        if axis is None or axis == 0:
            from ..util.functions import mean as _mean
            return _as_numpy_would(
                _mean(array, axis=axis, controller=False), numpy.average, array, axis)
        # axis > 0: per-block
        if weights is not None and type(weights) == VTKPartitionedArray:
            res = []
            for a, w in zip(array.arrays, weights.arrays):
                if a is not NoneArray:
                    res.append(numpy.average(a, axis=axis, weights=w, **kwargs))
                else:
                    res.append(NoneArray)
        else:
            res = []
            for a in array.arrays:
                if a is not NoneArray:
                    res.append(numpy.average(a, axis=axis, weights=weights, **kwargs))
                else:
                    res.append(NoneArray)
        return VTKPartitionedArray(
            res, dataset=array.dataset, association=array.association)
    return numpy.average(array, axis=axis, weights=weights, **kwargs)

@_override_numpy(numpy.histogram)
def histogram(array, bins=10, range=None, density=None, weights=None, **kwargs):
    """Per-block histogram with consistent bins, counts summed."""
    if type(array) == VTKPartitionedArray:
        blocks, w_blocks = _owned_blocks(array, weights=weights)
        if isinstance(bins, str):
            values = _concatenate_blocks(blocks)
            w = None if weights is None else _concatenate_blocks(
                [w for a, w in zip(blocks, w_blocks) if a is not NoneArray])
            return numpy.histogram(values, bins=bins, range=range, density=density, weights=w)
        if isinstance(bins, (int, numpy.integer)):
            extrema = []
            if range is None:
                for a in blocks:
                    if a is not NoneArray and numpy.size(a):
                        extrema.extend((numpy.min(a), numpy.max(a)))
            bins = numpy.histogram_bin_edges(extrema, bins=bins, range=range)
            range = None
        total_counts = None
        for a, w in zip(blocks, w_blocks):
            if a is not NoneArray:
                counts, edges = numpy.histogram(
                    a, bins=bins, range=range, density=False,
                    weights=w, **kwargs)
                if total_counts is None:
                    total_counts = counts.astype(numpy.float64)
                else:
                    total_counts += counts
        if total_counts is None:
            total_counts = numpy.zeros(len(bins) - 1, dtype=numpy.float64)
            edges = numpy.asarray(bins)
        if density:
            bin_widths = numpy.diff(edges)
            total = total_counts.sum()
            if total > 0:
                total_counts = total_counts / (total * bin_widths)
        return total_counts, edges
    return numpy.histogram(
        array, bins=bins, range=range, density=density,
        weights=weights, **kwargs)

@_override_numpy(numpy.bincount)
def bincount(array, weights=None, minlength=0, **kwargs):
    """Per-block bincount, counts summed."""
    if type(array) == VTKPartitionedArray:
        total = None
        blocks, w_blocks = _owned_blocks(array, weights=weights)
        for a, w in zip(blocks, w_blocks):
            if a is not NoneArray:
                counts = numpy.bincount(
                    numpy.asarray(a).ravel(), weights=w,
                    minlength=minlength, **kwargs)
                if total is None:
                    total = counts
                else:
                    # Zero-pad shorter array to match lengths
                    max_len = _builtin_max(len(counts), len(total))
                    if len(total) < max_len:
                        padded = numpy.zeros(max_len, dtype=total.dtype)
                        padded[:len(total)] = total
                        total = padded
                    if len(counts) < max_len:
                        padded = numpy.zeros(max_len, dtype=counts.dtype)
                        padded[:len(counts)] = counts
                        counts = padded
                    total = total + counts
        if total is None:
            return numpy.zeros(minlength, dtype=numpy.intp)
        return total
    return numpy.bincount(array, weights=weights, minlength=minlength, **kwargs)


# VTK's invalid/empty bounds sentinel: (xmin>xmax, ymin>ymax, zmin>zmax)
_INVALID_BOUNDS = (1e299, -1e299, 1e299, -1e299, 1e299, -1e299)


class VTKPartitionedPoints(object):
    """Composite-dataset analog of ``vtkPoints``.

    Aggregates the ``vtkPoints`` from each non-null leaf of a
    composite dataset and exposes a subset of the ``vtkPoints`` API.
    The ``data`` property returns a ``VTKPartitionedArray`` wrapping
    the per-leaf coordinate arrays, so ``composite.points.data`` is
    numpy-indexable in the same way ``dataset.points.data`` is for
    non-composite datasets.
    """

    def __init__(self, points):
        self._points = list(points)

    @property
    def data(self):
        """Numpy-indexable VTKPartitionedArray of per-leaf data arrays."""
        arrays = [p.data if p is not None else NoneArray for p in self._points]
        return VTKPartitionedArray(arrays)

    @property
    def number_of_points(self):
        """Total number of points across all leaves."""
        return _builtin_sum(
            p.number_of_points for p in self._points if p is not None
        )

    @property
    def bounds(self):
        """Union of per-leaf bounds as ``(xmin, xmax, ymin, ymax, zmin, zmax)``.

        Returns VTK's invalid-bounds sentinel when no leaf has points.
        """
        bs = [p.bounds for p in self._points if p is not None]
        if not bs:
            return _INVALID_BOUNDS
        a = numpy.array(bs)
        return (
            float(a[:, 0].min()), float(a[:, 1].max()),
            float(a[:, 2].min()), float(a[:, 3].max()),
            float(a[:, 4].min()), float(a[:, 5].max()),
        )

    def __len__(self):
        return self.number_of_points

    def __iter__(self):
        """Iterate over the per-leaf vtkPoints (skipping ``None`` leaves)."""
        return (p for p in self._points if p is not None)

    def __repr__(self):
        return "VTKPartitionedPoints(%d points)" % self.number_of_points


# Order statistics and the NaN-ignoring reductions: over all the tuples,
# each point and cell counts once (see _owned_blocks). Over other axes,
# they work on all the values, like any function without an override.

for _func, _generate in (
        (numpy.median, True), (numpy.percentile, True), (numpy.quantile, True),
        (numpy.nanmedian, True), (numpy.nanpercentile, True),
        (numpy.nanquantile, True), (numpy.nansum, True), (numpy.nanmean, True),
        (numpy.nanvar, True), (numpy.nanstd, True), (numpy.nanprod, True),
        (numpy.nanmin, False), (numpy.nanmax, False)):
    _over_owned(_func, _generate)
del _func, _generate
