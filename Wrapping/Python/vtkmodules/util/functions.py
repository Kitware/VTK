"""Algorithm module for the new VTK array types.

This module provides algorithms (reductions, VTK filter wrappers, vector/matrix
ops, cell quality metrics) that work with the new array mixin classes
(VTKAOSArray, VTKSOAArray, VTKAffineArray, VTKConstantArray, VTKPartitionedArray).

It is a self-contained reimplementation of the functionality in the three legacy
modules (internal_algorithms, numpy_algorithms, algorithms) from
``numpy_interface/``, using:

- ``VTKPartitionedArray``  instead of ``dsa.VTKCompositeDataArray``
- ``NoneArray``          from ``utils.py`` instead of ``dsa.NoneArray``
- Lowercase properties   (``.dataset``, ``.association``, ``.arrays``)
- No ``dsa.vtkDataArrayToVTKArray()`` wrapping — the override mechanism
  handles types automatically.

The old modules remain in place for backward compatibility with
``dataset_adapter``.
"""
import numpy
from typing import Union

from ..numpy_interface.utils import ArrayAssociation, NoneArray, reshape_append_ones
from ..numpy_interface.vtk_partitioned_array import VTKPartitionedArray, _mark_per_block

from vtkmodules.util import numpy_support
from vtkmodules.vtkCommonDataModel import vtkImageData

try:
    from ..vtkParallelCore import vtkCommunicator, vtkMultiProcessController
except ImportError:
    vtkCommunicator = None
    vtkMultiProcessController = None

# ---------------------------------------------------------------------------
# Builtin aliases (shadow protection)
# ---------------------------------------------------------------------------
_builtin_min = min
_builtin_max = max
_builtin_sum = sum
_builtin_all = all

# ---------------------------------------------------------------------------
# Helper: wrap numpy result as VTK array
# ---------------------------------------------------------------------------

def _to_vtk_array(result, source):
    """Wrap a numpy result as a VTK array, copying metadata from *source*.

    If *result* is an ndarray whose first dimension matches *source*,
    creates a VTK-backed array with association/dataset propagated.
    Returns the result unchanged for scalars, 0-d arrays, or mismatched shapes.
    """
    if not isinstance(result, numpy.ndarray) or result.ndim == 0:
        return result
    if result.ndim > 2 or result.dtype == numpy.bool_:
        # VTK arrays can only be 1D or 2D, and masks are numpy bool arrays.
        return result
    src_n = source.shape[0] if hasattr(source, 'shape') else -1
    if result.shape[0] != src_n:
        return result
    vtk_arr = numpy_support.numpy_to_vtk(result)
    if hasattr(source, '_association'):
        vtk_arr._association = source._association
    if hasattr(source, '_set_dataset'):
        ds = source.dataset if hasattr(source, 'dataset') else None
        vtk_arr._set_dataset(ds)
    return vtk_arr

# ===========================================================================
# Section 3: Composite dispatch utilities
# ===========================================================================

def _has_data(array):
    """Return whether ``array`` has values.

    ``NoneArray`` has none, and neither does an array with zero tuples, which
    is what an empty filter output usually keeps.
    """
    return array is not NoneArray and numpy.size(array) > 0

def _apply_func2(func, array, args):
    """Apply *func* to each block of a VTKPartitionedArray. Returns a list."""
    if array is NoneArray:
        return []
    res = []
    for a in array.arrays:
        if a is NoneArray:
            res.append(NoneArray)
        else:
            res.append(func(a, *args))
    return res

def apply_ufunc(func, array, args=()):
    """Apply a unary function to each block of a VTKPartitionedArray.
    Plain arrays and NoneArray are also supported."""
    if array is NoneArray:
        return NoneArray
    elif isinstance(array, VTKPartitionedArray):
        return VTKPartitionedArray(
            _apply_func2(func, array, args), dataset=array.dataset)
    else:
        return func(array, *args)

def apply_dfunc(dfunc, array1, val2):
    """Apply a binary function across composite / plain arrays."""
    if isinstance(array1, VTKPartitionedArray) and isinstance(val2, VTKPartitionedArray):
        res = []
        for a1, a2 in zip(array1.arrays, val2.arrays):
            if a1 is NoneArray or a2 is NoneArray:
                res.append(NoneArray)
            else:
                l = reshape_append_ones(a1, a2)
                res.append(dfunc(l[0], l[1]))
        return VTKPartitionedArray(res, dataset=array1.dataset)
    elif isinstance(array1, VTKPartitionedArray):
        res = []
        for a in array1.arrays:
            if a is NoneArray:
                res.append(NoneArray)
            else:
                l = reshape_append_ones(a, val2)
                res.append(dfunc(l[0], l[1]))
        return VTKPartitionedArray(res, dataset=array1.dataset)
    elif array1 is NoneArray:
        return NoneArray
    elif isinstance(val2, numpy.ndarray):
        return dfunc(array1, val2)
    else:
        l = reshape_append_ones(array1, val2)
        return dfunc(l[0], l[1])

def _make_ufunc(ufunc):
    """Factory: wrap a unary function for composite dispatch."""
    def new_ufunc(array, *args):
        return apply_ufunc(ufunc, array, args)
    return new_ufunc

def _make_dfunc(dfunc):
    """Factory: wrap a binary function for composite dispatch."""
    def new_dfunc(array1, val2):
        return apply_dfunc(dfunc, array1, val2)
    return new_dfunc

def _make_dsfunc(dsfunc):
    """Factory: wrap a (array, dataset) function for composite dispatch."""
    from .data_model import CompositeDataSetBase
    def new_dsfunc(array, ds=None):
        if isinstance(array, VTKPartitionedArray):
            comp_ds = ds if ds is not None else array.dataset
            res = []
            if comp_ds is not None and isinstance(comp_ds, CompositeDataSetBase):
                for a, block_ds in zip(array.arrays, comp_ds):
                    if a is NoneArray:
                        res.append(NoneArray)
                    else:
                        res.append(dsfunc(a, block_ds))
            else:
                for a in array.arrays:
                    if a is NoneArray:
                        res.append(NoneArray)
                    else:
                        res.append(dsfunc(a, ds))
            return VTKPartitionedArray(res, dataset=comp_ds)
        elif array is NoneArray:
            return NoneArray
        else:
            return dsfunc(array, ds)
    return new_dsfunc

def _make_dsfunc2(dsfunc):
    """Factory: wrap a (dataset) function for composite dispatch."""
    from .data_model import CompositeDataSetBase
    def new_dsfunc2(ds):
        if isinstance(ds, CompositeDataSetBase):
            res = []
            for dataset in ds:
                res.append(dsfunc(dataset))
            return VTKPartitionedArray(res, dataset=ds)
        else:
            return dsfunc(ds)
    return new_dsfunc2

# ===========================================================================
# Section 4: MPI utilities
# ===========================================================================

# The reductions use vtkMultiProcessController.AllReduce.

def _mpi_controller(controller):
    """Return the controller to reduce across ranks with, or None.

    Without a ``controller``, uses the global controller. Only an MPI
    controller reduces, so passing ``False`` or a ``vtkDummyController``
    keeps a reduction local.
    """
    if controller is None and vtkMultiProcessController is not None:
        controller = vtkMultiProcessController.GetGlobalController()
    if controller and controller.IsA("vtkMPIController"):
        return controller
    return None

def _allreduce(controller, values, op):
    """Reduce ``values`` across the ranks of ``controller``.

    ``op`` is ``'sum'``, ``'min'``, ``'max'`` or ``'and'``. Returns an array
    with the shape and dtype of ``values``.
    """
    values = numpy.asarray(values)
    send = values
    if op == 'and':
        # MPI defines the logical operations on integers only.
        send = values != 0
    if send.dtype == numpy.bool_:
        send = send.astype(numpy.int8)
    send = numpy.ascontiguousarray(send).ravel()
    vtk_send = numpy_support.numpy_to_vtk(send, deep=True)
    vtk_recv = numpy_support.numpy_to_vtk(numpy.zeros_like(send), deep=True)
    vtk_op = {
        'sum': vtkCommunicator.SUM_OP,
        'min': vtkCommunicator.MIN_OP,
        'max': vtkCommunicator.MAX_OP,
        'and': vtkCommunicator.LOGICAL_AND_OP,
    }[op]
    if not controller.AllReduce(vtk_send, vtk_recv, vtk_op):
        raise RuntimeError(f"AllReduce ({op}) failed")
    result = numpy_support.vtk_to_numpy(vtk_recv).reshape(values.shape)
    return result.astype(values.dtype, copy=False)

def _reduce_dims(array, controller):
    dims = numpy.array([0, 0], dtype=numpy.int32)
    if array is not NoneArray:
        shp = numpy.shape(array)
        if len(shp) == 0:
            dims = numpy.array([1, 0], dtype=numpy.int32)
        elif len(shp) == 1:
            dims = numpy.array([shp[0], 0], dtype=numpy.int32)
        else:
            dims = numpy.array(shp, dtype=numpy.int32)
    max_dims = _allreduce(controller, dims, 'max')

    if max_dims[1] == 0:
        max_dims = numpy.array((max_dims[0],))
        size = max_dims[0]
    else:
        size = max_dims[0] * max_dims[1]

    if max_dims[0] == 1:
        max_dims = 1

    return (max_dims, size)

# ---------------------------------------------------------------------------
# Ghost points and cells
# ---------------------------------------------------------------------------
#
# The partitions of a mesh share the points on their common boundaries, and
# ghost cells are copies of cells that another partition owns. So that every
# point and cell counts once, the reductions over all the tuples (axis None
# or 0) skip the tuples that the ghost array (vtkGhostType) marks as
# duplicates, or with a bit that the point or cell data skips in its ranges
# (GetGhostsToSkip(): hidden points, hidden and refined cells).
#
# The pieces of a mesh often don't mark the points they share: the
# partitions of a vtkPartitionedDataSet, or one dataset per rank, usually
# have no ghost array, and a blanked structured grid's marks only its hidden
# points. For the reductions that count values (all but min, max and all),
# the points they share are marked
# with vtkGhostCellsGenerator, which adds no ghost cells. The data isn't
# changed: the marks are kept here, for as long as the data isn't modified,
# and the points that the pieces' own ghost arrays skip are still skipped.

_GHOST_CACHE_SIZE = 8
_ghost_cache = {}


def _reduction_controller(controller):
    """The MPI controller of a reduction over more than one rank, or None."""
    controller = _mpi_controller(controller)
    if controller is not None and controller.GetNumberOfProcesses() > 1:
        return controller
    return None


def _ghost_block_info(block, leaf=None, leaf_association=None):
    """``(dataset, association)`` for a block whose tuples are the points or
    cells of its dataset, else None. A block without a dataset, such as a
    comparison result, which is a NumPy array, can take ``leaf`` and
    ``leaf_association`` from its partitioned array."""
    if not _has_data(block) or numpy.ndim(block) == 0:
        return None
    dataset = getattr(block, 'dataset', None)
    association = getattr(block, 'association', None)
    if dataset is None:
        dataset, association = leaf, leaf_association
    if dataset is None or not dataset.IsA('vtkDataSet'):
        return None
    if association == ArrayAssociation.POINT:
        count = dataset.GetNumberOfPoints()
    elif association == ArrayAssociation.CELL:
        count = dataset.GetNumberOfCells()
    else:
        return None
    if numpy.shape(block)[0] != count:
        return None
    return dataset, association


def _ghost_keep_mask(attributes, association, ghosts):
    """The tuples to keep, given the ghost values ``ghosts``."""
    from ..vtkCommonDataModel import vtkDataSetAttributes
    if association == ArrayAssociation.POINT:
        duplicate = vtkDataSetAttributes.DUPLICATEPOINT
    else:
        duplicate = vtkDataSetAttributes.DUPLICATECELL
    skip = duplicate | attributes.GetGhostsToSkip()
    return (numpy.asarray(ghosts) & skip) == 0


def _existing_ghost_mask(dataset, association):
    """The tuples to keep according to the dataset's ghost array, or None if
    it has none."""
    from ..vtkCommonDataModel import vtkDataSetAttributes
    if association == ArrayAssociation.POINT:
        attributes = dataset.GetPointData()
    else:
        attributes = dataset.GetCellData()
    ghosts = attributes.GetArray(vtkDataSetAttributes.GhostArrayName())
    if ghosts is None:
        return None
    return _ghost_keep_mask(
        attributes, association, numpy_support.vtk_to_numpy(ghosts))


def _structured_input_ids(ds, out, ids):
    """Map a trimmed structured extent back into the input extent."""
    extent = numpy.asarray(ds.GetExtent()).reshape(3, 2)
    trimmed = numpy.asarray(out.GetExtent()).reshape(3, 2) - extent[:, :1]
    shape = trimmed[:, 1] - trimmed[:, 0] + 1
    dims = extent[:, 1] - extent[:, 0] + 1
    ijk = numpy.unravel_index(ids, tuple(shape[::-1]))
    return numpy.ravel_multi_index(
        tuple(index + lo for index, lo in zip(ijk, trimmed[::-1, 0])), tuple(dims[::-1]))


def _elect_visible_copies(masks, candidates, controller):
    """Keep the first eligible copy when VTK's chosen owner was excluded.

    The generator copied the same owner tag onto every duplicate, even
    across ranks. Only contested points participate in this exchange.
    """
    rank = controller.GetLocalProcessId() if controller is not None else 0
    rows = [numpy.column_stack((tags, numpy.full(len(ids), rank),
                                numpy.full(len(ids), block), ids))
            for block, ids, tags in candidates]
    rows = numpy.concatenate(rows) if rows else numpy.empty((0, 5), dtype=numpy.int64)
    if controller is not None:
        send = numpy_support.numpy_to_vtk(rows)
        recv = send.NewInstance()
        if not controller.AllGatherV(send, recv):
            raise RuntimeError("Could not gather point ownership candidates")
        rows = numpy_support.vtk_to_numpy(recv).reshape(-1, 5)
    if len(rows):
        _, first = numpy.unique(rows[:, :2], axis=0, return_index=True)
        local = rows[first]
        local = local[local[:, 2] == rank]
        for block in numpy.unique(local[:, 3]):
            masks[block][local[local[:, 3] == block, 4]] = True


def _generate_point_masks(datasets, existing, controller, has_exclusions):
    from ..vtkCommonDataModel import vtkDataSetAttributes as DSA, vtkPartitionedDataSet
    from ..vtkFiltersParallelDIY2 import vtkGhostCellsGenerator
    from ..vtkParallelCore import vtkDummyController

    rank = controller.GetLocalProcessId() if controller is not None else 0
    pieces = vtkPartitionedDataSet()
    input_ids = []
    offset = 0
    for i, (ds, keep) in enumerate(zip(datasets, existing)):
        # Pass just the topology and the attributes used for matching and
        # peeling. The reduction never needs copies of the user's fields.
        part = ds.NewInstance()
        part.CopyStructure(ds)
        gids = ds.GetPointData().GetGlobalIds()
        if gids is not None:
            # The input ids may be unnamed or use one of our scratch names.
            ids = gids.NewInstance()
            ids.ShallowCopy(gids)
            ids.SetName('_vtkReductionGlobalIds')
            part.GetPointData().SetGlobalIds(ids)
        if ds.GetCellGhostArray() is not None:
            part.GetCellData().AddArray(ds.GetCellGhostArray())
        if has_exclusions:
            # Eligible owners have a negative tag. Other owners identify
            # the shared point by rank and a rank-local unique point id.
            n = ds.GetNumberOfPoints()
            tags = numpy.full((n, 2), -1, dtype=numpy.int64)
            if keep is not None:
                ids = numpy.flatnonzero(~keep)
                tags[ids, 0] = rank
                tags[ids, 1] = offset + ids
            part.point_data['_vtkReductionOwner'] = tags
            offset += n
        ids = None
        unstructured = ds.IsA('vtkUnstructuredGrid') or ds.IsA('vtkPolyData')
        if unstructured and ds.GetCellGhostArray() is not None:
            # These meshes renumber their points when peeling ghost cells.
            # Establish that numbering before exchanging interface tuples.
            part.point_data['_vtkReductionInputId'] = numpy.arange(ds.GetNumberOfPoints())
            part.GetPointData().CopyGlobalIdsOn()
            part.RemoveGhostCells()
            ids = numpy.asarray(part.point_data['_vtkReductionInputId'])
            part.GetPointData().RemoveArray('_vtkReductionInputId')
            part.GetCellData().RemoveArray(DSA.GhostArrayName())
        input_ids.append(ids)
        pieces.SetPartition(i, part)

    generator = vtkGhostCellsGenerator()
    generator.SetController(controller if controller is not None else vtkDummyController())
    generator.BuildIfRequiredOff()
    generator.SetNumberOfGhostLayers(0)
    generator.SetInputDataObject(pieces)
    generator.Update()

    outputs = [generator.GetOutputDataObject(0).GetPartition(i) for i in range(len(datasets))]
    failed = any(out is None or (out.GetNumberOfPoints() and out.GetPointGhostArray() is None)
                 for out in outputs)
    if controller is not None:
        failed = _allreduce(controller, numpy.int32(failed), 'max')
    if failed:
        raise RuntimeError("Could not determine shared point ownership")

    masks = []
    candidates = []
    for i, (ds, keep, out) in enumerate(zip(datasets, existing, outputs)):
        ghosts = out.GetPointGhostArray()
        if ghosts is None:
            masks.append(keep)
            continue
        duplicate = numpy.flatnonzero(numpy_support.vtk_to_numpy(ghosts) & DSA.DUPLICATEPOINT)
        ids = duplicate
        if input_ids[i] is not None:
            ids = input_ids[i][duplicate]
        elif len(duplicate) and out.GetNumberOfPoints() != ds.GetNumberOfPoints():
            ids = _structured_input_ids(ds, out, duplicate)
        mask = numpy.ones(ds.GetNumberOfPoints(), dtype=bool) if keep is None else keep.copy()
        if has_exclusions:
            tags = numpy.asarray(out.point_data['_vtkReductionOwner'])[duplicate]
            contest = mask[ids] & (tags[:, 0] >= 0)
            if numpy.any(contest):
                candidates.append((i, ids[contest], tags[contest]))
        mask[ids] = False
        masks.append(mask)
    if has_exclusions:
        _elect_visible_copies(masks, candidates, controller)
    return [None if mask is None or numpy.all(mask) else mask for mask in masks]


def _ghost_masks(array, controller, generate=True, per_block=False):
    """The blocks of ``array`` (itself, unless it is partitioned) and, for
    each, the mask of the tuples that the reductions keep, or None to keep
    them all.

    ``controller`` is the MPI controller of the reduction, or None for a
    reduction on this rank only. With ``generate``, marks shared points among
    the eligible tuples. All ranks of the controller must participate,
    including ranks without data. Per-block reductions use only local marks.
    """
    if isinstance(array, VTKPartitionedArray):
        blocks = list(array.arrays)
        composite = array.dataset
    elif array is NoneArray:
        blocks, composite = [], None
    else:
        blocks, composite = [array], None
    # The leaves of the composite dataset, one per block, in the order of
    # the blocks.
    leaves = [None] * len(blocks)
    association = None
    if composite is not None:
        association = array.association
        found = [leaf for leaf in composite]
        if len(found) == len(blocks):
            leaves = found
    infos = [_ghost_block_info(b, leaf, association)
             for b, leaf in zip(blocks, leaves)]
    masks = [None if info is None else _existing_ghost_mask(*info)
             for info in infos]

    if per_block:
        return blocks, masks

    points = [k for k, info in enumerate(infos)
              if info is not None and info[1] == ArrayAssociation.POINT]
    datasets = [infos[k][0] for k in points]
    separate = composite is not None and not composite.IsA('vtkPartitionedDataSet')
    # Each communicator caches only its last collective generation. If any
    # rank's input or cache entry changed, every rank regenerates together.
    signature = tuple((d.GetAddressAsString('vtkObject'), d.GetMTime()) for d in datasets)
    key = controller.GetCommunicator() if controller is not None else signature
    cached = _ghost_cache.get(key) if generate else None
    stale = cached is None or cached[0] != signature
    types = [info[0].GetDataObjectType() for info in infos if info is not None]
    # The min and max agree for a homogeneous mesh. Empty ranks contribute
    # only sentinels to the two maxima.
    flags = numpy.array([_builtin_max(types, default=-1),
                         -_builtin_min(types, default=numpy.iinfo(numpy.int32).max),
                         separate], dtype=numpy.int64)
    if controller is not None:
        flags = _allreduce(controller, flags, 'max')
    largest, minus_smallest, separate = flags
    if separate:
        return blocks, masks
    if largest >= 0 and largest != -minus_smallest:
        raise ValueError("Mesh reductions require all partitions to have the same dataset type")
    if generate:
        exclusions = any(masks[k] is not None and not numpy.all(masks[k]) for k in points)
        flags = numpy.array([len(points), stale, exclusions], dtype=numpy.int64)
        if controller is not None:
            flags = _allreduce(controller, flags, 'sum')
        npieces, stale, exclusions = flags
        if npieces > 1:
            if stale:
                owned = _generate_point_masks(datasets, [masks[k] for k in points],
                                              controller, exclusions)
                if key not in _ghost_cache and len(_ghost_cache) >= _GHOST_CACHE_SIZE:
                    _ghost_cache.pop(next(iter(_ghost_cache)))
                _ghost_cache[key] = (signature, owned)
            else:
                owned = cached[1]
            for k, mask in zip(points, owned):
                masks[k] = mask
    return blocks, masks


def _apply_ghost_masks(blocks, masks):
    """The blocks without the tuples their masks drop."""
    return [block if mask is None or block is NoneArray
            else numpy.asarray(block)[mask]
            for block, mask in zip(blocks, masks)]


def _skip_ghosts(array, axis, controller, generate=True):
    """``array`` without the ghost tuples that a reduction over ``axis``
    skips, as NumPy arrays (in a VTKPartitionedArray for a partitioned
    array). Without ghosts to skip, returns ``array`` itself. See
    ``_ghost_masks`` for ``controller`` and ``generate``.
    """
    if axis is not None and axis != 0:
        return array
    blocks, masks = _ghost_masks(array, controller, generate)
    if _builtin_all(mask is None for mask in masks):
        return array
    kept = _apply_ghost_masks(blocks, masks)
    if isinstance(array, VTKPartitionedArray):
        return VTKPartitionedArray(kept)
    return kept[0]


def global_func(impl, array, axis, controller):
    """Reduction driver with MPI parallel support."""
    if isinstance(array, VTKPartitionedArray):
        if axis is None or axis == 0:
            res = impl.serial_composite(array, axis)
        else:
            res = apply_ufunc(impl.op(), array, (axis,))
    elif (axis is None or axis == 0) and not _has_data(array):
        res = NoneArray
    else:
        res = impl.op()(array, axis)
        if res is not NoneArray:
            res = res.astype(numpy.float64)

    if res is None:
        # serial_composite() found no blocks with data.
        res = NoneArray

    if axis is None or axis == 0:
        controller = _mpi_controller(controller)
        if controller is not None and controller.GetNumberOfProcesses() > 1:
            max_dims, size = _reduce_dims(res, controller)

            if size == 0:
                return NoneArray

            if res is NoneArray:
                if numpy.isscalar(max_dims):
                    max_dims = ()
                # Filled with the identity of the reduction, so the
                # result has its dtype (bool for all()).
                res = numpy.full(max_dims, impl.default(),
                                 dtype=numpy.result_type(impl.default()))

            res_recv = _allreduce(controller, res, impl.reduce_op)
            if array is NoneArray:
                return NoneArray
            res = res_recv

    return res

def _local_array_count(array, axis):
    if array is NoneArray:
        return numpy.int64(0)
    elif axis is None:
        return numpy.int64(array.size)
    else:
        return numpy.int64(numpy.shape(array)[0])

def array_count(array, axis, controller):
    """Count elements in a VTK or NumPy array, with MPI support. Ghost
    points and cells don't count."""
    array = _skip_ghosts(array, axis, _reduction_controller(controller))
    return _global_count(array, axis, controller)

def _global_count(array, axis, controller):
    if array is NoneArray:
        size = numpy.int64(0)
    elif axis is None:
        size = numpy.int64(array.size)
    else:
        size = numpy.int64(numpy.shape(array)[0])

    controller = _mpi_controller(controller)
    if controller is not None:
        size = _allreduce(controller, size, 'sum')

    return size

# ===========================================================================
# Section 5: Private VTK filter helpers
# ===========================================================================

def _cell_derivatives(array, dataset, attribute_type, filter):
    from vtkmodules.vtkFiltersCore import vtkCellDataToPointData

    if not dataset:
        raise RuntimeError('Need a dataset to compute _cell_derivatives.')

    # Save association before numpy conversion strips it
    assoc = array._association

    # Convert to contiguous numpy for VTK filter input
    arr = numpy.asarray(array)
    if arr.ndim == 1:
        arr = arr.reshape((arr.shape[0], 1))

    ncomp = arr.shape[1]
    if attribute_type == 'scalars' and ncomp != 1:
        raise RuntimeError('This function expects scalars. '
                           'Input shape ' + str(arr.shape))
    if attribute_type == 'vectors' and ncomp != 3:
        raise RuntimeError('This function expects vectors. '
                           'Input shape ' + str(arr.shape))

    if not arr.flags.contiguous:
        arr = arr.copy()
    varray = numpy_support.numpy_to_vtk(arr)

    if attribute_type == 'scalars':
        varray.SetName('scalars')
    else:
        varray.SetName('vectors')

    ds = dataset.NewInstance()
    ds.UnRegister(None)
    ds.CopyStructure(dataset)

    if ArrayAssociation.FIELD == assoc:
        raise RuntimeError('Unknown data association. Data should be associated with points or cells.')

    if ArrayAssociation.POINT == assoc:
        if arr.shape[0] != dataset.GetNumberOfPoints():
            raise RuntimeError('The number of points does not match the number of tuples in the array')
        if attribute_type == 'scalars':
            ds.GetPointData().SetScalars(varray)
        else:
            ds.GetPointData().SetVectors(varray)
    elif ArrayAssociation.CELL == assoc:
        if arr.shape[0] != dataset.GetNumberOfCells():
            raise RuntimeError('The number of does not match the number of tuples in the array')

        ds2 = dataset.NewInstance()
        ds2.UnRegister(None)
        ds2.CopyStructure(dataset)

        if attribute_type == 'scalars':
            ds2.GetCellData().SetScalars(varray)
        else:
            ds2.GetCellData().SetVectors(varray)

        c2p = vtkCellDataToPointData()
        c2p.SetInputData(ds2)
        c2p.Update()

        if attribute_type == 'scalars':
            ds.GetPointData().SetScalars(c2p.GetOutput().GetPointData().GetScalars())
        else:
            ds.GetPointData().SetVectors(c2p.GetOutput().GetPointData().GetVectors())

    filter.SetInputData(ds)

    if ArrayAssociation.POINT == assoc:
        c2p = vtkCellDataToPointData()
        c2p.SetInputConnection(filter.GetOutputPort())
        c2p.Update()
        return c2p.GetOutput().GetPointData()
    elif ArrayAssociation.CELL == assoc:
        filter.Update()
        return filter.GetOutput().GetCellData()
    else:
        raise RuntimeError('Unknown data association. Data should be associated with points or cells.')

def _cell_quality(dataset, quality):
    from vtkmodules.vtkFiltersVerdict import vtkCellQuality

    if not dataset:
        raise RuntimeError('Need a dataset to compute _cell_quality')

    ds = dataset.NewInstance()
    ds.UnRegister(None)
    ds.CopyStructure(dataset)

    filter = vtkCellQuality()
    filter.SetInputData(ds)

    if   "area"         == quality: filter.SetQualityMeasureToArea()
    elif "aspect"       == quality: filter.SetQualityMeasureToAspectRatio()
    elif "aspect_gamma" == quality: filter.SetQualityMeasureToAspectGamma()
    elif "condition"    == quality: filter.SetQualityMeasureToCondition()
    elif "diagonal"     == quality: filter.SetQualityMeasureToDiagonal()
    elif "jacobian"     == quality: filter.SetQualityMeasureToJacobian()
    elif "max_angle"    == quality: filter.SetQualityMeasureToMaxAngle()
    elif "shear"        == quality: filter.SetQualityMeasureToShear()
    elif "skew"         == quality: filter.SetQualityMeasureToSkew()
    elif "min_angle"    == quality: filter.SetQualityMeasureToMinAngle()
    elif "volume"       == quality: filter.SetQualityMeasureToVolume()
    else: raise RuntimeError('Unknown cell quality [' + quality + '].')

    filter.Update()

    ans = filter.GetOutput().GetCellData().GetArray("CellQuality")
    ans._association = ArrayAssociation.CELL
    # Its tuples are the cells or points of the input dataset.
    ans._set_dataset(dataset)

    return ans

def _is_vtk_tensor_array(array):
    """Whether *array* is a VTK array of 3x3 tensors in VTK's own layout.

    VTK stores a tensor as 9 components, row-major, which is what
    gradient() of a vector and strain() return. Only VTK arrays are read
    this way; a plain 2-D ndarray keeps its meaning as one matrix.
    """
    return (hasattr(array, "GetNumberOfComponents")
            and array.ndim == 2 and array.shape[1] == 9)

def _matrix_math_filter(array, operation):
    from vtkmodules.vtkFiltersVerdict import vtkMatrixMathFilter

    if operation not in ['Determinant', 'Inverse', 'Eigenvalue', 'Eigenvector']:
        raise RuntimeError('Unknown quality measure [' + operation + ']'
                           ' Supported are [Determinant, Inverse, Eigenvalue, Eigenvector]')

    if _is_vtk_tensor_array(array):
        pass  # already the 9-component layout vtkMatrixMathFilter reads
    elif array.ndim != 3:
        raise RuntimeError(operation + ' only works for an array of matrices(3D array)'
                           ' or of 9-component tensors. Input shape ' + str(array.shape))
    elif array.shape[1] != array.shape[2]:
        raise RuntimeError(operation + ' requires an array of 2D square matrices.'
                           ' Input shape ' + str(array.shape))

    assoc = getattr(array, '_association', None)
    ds_ref = getattr(array, 'dataset', None)

    arr = numpy.asarray(array)
    if not arr.flags.contiguous:
        arr = arr.copy()

    arr = arr.reshape(arr.shape[0], -1)

    ds = vtkImageData()
    ds.SetDimensions(arr.shape[0], 1, 1)

    varray = numpy_support.numpy_to_vtk(arr)
    varray.SetName('tensors')
    ds.GetPointData().SetTensors(varray)

    filter = vtkMatrixMathFilter()

    if   operation == 'Determinant':  filter.SetOperationToDeterminant()
    elif operation == 'Inverse':      filter.SetOperationToInverse()
    elif operation == 'Eigenvalue':   filter.SetOperationToEigenvalue()
    elif operation == 'Eigenvector':  filter.SetOperationToEigenvector()

    filter.SetInputData(ds)
    filter.Update()

    ans = filter.GetOutput().GetPointData().GetArray(operation)

    if assoc is not None:
        ans._association = assoc
    if ds_ref is not None:
        ans._set_dataset(ds_ref)

    return ans

# ===========================================================================
# Section 6: Private single-array implementations
# ===========================================================================

def _sum(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.sum(array, axis)

def _max(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.max(array, axis)

def _min(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.min(array, axis)

def _all(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.all(numpy.array(array), axis)

def _mean(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.mean(numpy.array(array), axis)

def _var(array, axis=None):
    if array is NoneArray:
        return NoneArray
    return numpy.var(array, axis)

def _cross(x, y):
    if x is NoneArray or y is NoneArray:
        return NoneArray

    if x.ndim != y.ndim or x.shape != y.shape:
        raise RuntimeError('Both operands must have same dimension and shape.'
                           ' Input shapes ' + str(x.shape) + ' and ' + str(y.shape))

    if x.ndim != 1 and x.ndim != 2:
        raise RuntimeError('Cross only works for 3D vectors or an array of 3D vectors.'
                           ' Input shapes ' + str(x.shape) + ' and ' + str(y.shape))

    if x.ndim == 1 and x.shape[0] != 3:
        raise RuntimeError('Cross only works for 3D vectors.'
                           ' Input shapes ' + str(x.shape) + ' and ' + str(y.shape))

    if x.ndim == 2 and x.shape[1] != 3:
        raise RuntimeError('Cross only works for an array of 3D vectors.'
                           'Input shapes ' + str(x.shape) + ' and ' + str(y.shape))

    return _to_vtk_array(numpy.cross(numpy.asarray(x), numpy.asarray(y)), x)

def _dot(a1, a2):
    if a1 is NoneArray or a2 is NoneArray:
        return NoneArray

    if a1.shape[1] != a2.shape[1]:
        raise RuntimeError('Dot product only works with vectors of same dimension.'
                           ' Input shapes ' + str(a1.shape) + ' and ' + str(a2.shape))
    m = numpy.asarray(a1) * numpy.asarray(a2)
    va = numpy.add.reduce(m, 1)
    return _to_vtk_array(va, a1)

def _mag(a):
    d = _dot(a, a)
    if d is NoneArray:
        return NoneArray
    result = numpy.sqrt(numpy.asarray(d))
    return _to_vtk_array(result, a)

def _matmul(a, b):
    ashape = a.shape
    if (len(ashape) == 3 and (ashape[1] != 3 or ashape[2] not in [1, 3])) \
       or (len(ashape) == 2 and ashape[1] != 3) \
       or (len(ashape) != 2 and len(ashape) != 3):
        return NoneArray

    bshape = b.shape
    if (len(bshape) == 3 and (bshape[1] != 3 or bshape[2] not in [1, 3])) \
       or (len(bshape) == 2 and bshape[1] != 3) \
       or (len(bshape) != 2 and len(bshape) != 3):
        return NoneArray

    aindices = "...j"
    if len(ashape) == 3:
        aindices = "...ij"

    bindices = "...j"
    if len(bshape) == 3:
        bindices = "...jk"

    indices = aindices + ',' + bindices
    result = numpy.einsum(indices, numpy.asarray(a), numpy.asarray(b))
    return _to_vtk_array(result, a)

def _norm(a):
    m = numpy.asarray(_mag(a)).reshape((a.shape[0], 1))
    return _to_vtk_array(numpy.asarray(a) / m, a)

def _det(array):
    return _matrix_math_filter(array, "Determinant")

def _eigenvalue(array):
    return _matrix_math_filter(array, "Eigenvalue")

def _eigenvector(array):
    return _matrix_math_filter(array, "Eigenvector")

def _inv(array):
    return _matrix_math_filter(array, "Inverse")

def _trace(array):
    arr = numpy.asarray(array)
    if _is_vtk_tensor_array(array):
        arr = arr.reshape(-1, 3, 3)
    ax1 = 0
    ax2 = 1
    if arr.ndim > 2:
        ax1 = 1
        ax2 = 2
    result = numpy.trace(arr, axis1=ax1, axis2=ax2)
    return _to_vtk_array(result, array)

def _curl(array, dataset=None):
    from vtkmodules.vtkFiltersGeneral import vtkCellDerivatives

    if not dataset:
        dataset = array.dataset
    if not dataset:
        raise RuntimeError('Need a dataset to compute curl.')

    if array.ndim != 2 or array.shape[1] != 3:
        raise RuntimeError('Curl only works with an array of 3D vectors.'
                           'Input shape ' + str(array.shape))

    cd = vtkCellDerivatives()
    cd.SetVectorModeToComputeVorticity()

    res = _cell_derivatives(array, dataset, 'vectors', cd)

    retVal = res.GetVectors()
    retVal.SetName("vorticity")

    retVal._association = array._association
    retVal._set_dataset(dataset)

    return retVal

def _gradient(array, dataset=None):
    from vtkmodules.vtkFiltersGeneral import vtkCellDerivatives

    if not dataset:
        dataset = array.dataset
    if not dataset:
        raise RuntimeError('Need a dataset to compute gradient')

    try:
        ncomp = array.shape[1]
    except IndexError:
        ncomp = 1
    if ncomp != 1 and ncomp != 3:
        raise RuntimeError('Gradient only works with scalars (1 component) and vectors (3 component)'
                           ' Input shape ' + str(array.shape))

    cd = vtkCellDerivatives()
    if ncomp == 1:
        attribute_type = 'scalars'
    else:
        attribute_type = 'vectors'

    res = _cell_derivatives(array, dataset, attribute_type, cd)

    if ncomp == 1:
        retVal = res.GetVectors()
    else:
        retVal = res.GetTensors()

    try:
        if array.GetName():
            retVal.SetName("gradient of " + array.GetName())
        else:
            retVal.SetName("gradient")
    except AttributeError:
        retVal.SetName("gradient")

    retVal._association = array._association
    retVal._set_dataset(dataset)

    return retVal

def _divergence(array, dataset=None):
    if not dataset:
        dataset = array.dataset
    if not dataset:
        raise RuntimeError('Need a dataset to compute divergence')

    if array.ndim != 2 or array.shape[1] != 3:
        raise RuntimeError('Divergence only works with an array of 3D vectors.'
                           ' Input shape ' + str(array.shape))

    g = _gradient(array, dataset)
    g_np = numpy.asarray(g).reshape(g.shape[0], 3, 3)

    result = numpy.add.reduce(g_np.diagonal(axis1=1, axis2=2), 1)
    return _to_vtk_array(result, array)

def _laplacian(array, dataset=None):
    if not dataset:
        dataset = array.dataset
    if not dataset:
        raise RuntimeError('Need a dataset to compute laplacian')
    ans = _gradient(array, dataset)
    return _divergence(ans, dataset)

def _strain(array, dataset=None):
    from vtkmodules.vtkFiltersGeneral import vtkCellDerivatives

    if not dataset:
        dataset = array.dataset
    if not dataset:
        raise RuntimeError('Need a dataset to compute strain')

    if 2 != array.ndim or 3 != array.shape[1]:
        raise RuntimeError('strain only works with an array of 3D vectors'
                           'Input shape ' + str(array.shape))

    cd = vtkCellDerivatives()
    cd.SetTensorModeToComputeStrain()

    res = _cell_derivatives(array, dataset, 'vectors', cd)

    retVal = res.GetTensors()
    retVal.SetName("strain")

    retVal._association = array._association
    retVal._set_dataset(dataset)

    return retVal

_vorticity = _curl

def _area(dataset):
    return _cell_quality(dataset, "area")

def _aspect(dataset):
    return _cell_quality(dataset, "aspect")

def _aspect_gamma(dataset):
    return _cell_quality(dataset, "aspect_gamma")

def _condition(dataset):
    return _cell_quality(dataset, "condition")

def _diagonal(dataset):
    return _cell_quality(dataset, "diagonal")

def _jacobian(dataset):
    return _cell_quality(dataset, "jacobian")

def _max_angle(dataset):
    return _cell_quality(dataset, "max_angle")

def _min_angle(dataset):
    return _cell_quality(dataset, "min_angle")

def _shear(dataset):
    return _cell_quality(dataset, "shear")

def _skew(dataset):
    return _cell_quality(dataset, "skew")

def _volume(dataset):
    from vtkmodules.vtkFiltersVerdict import vtkCellSizeFilter

    if not dataset:
        raise RuntimeError('Need a dataset to compute volume')

    ds = dataset.NewInstance()
    ds.UnRegister(None)
    ds.CopyStructure(dataset)

    filter = vtkCellSizeFilter()
    filter.SetInputData(ds)
    filter.ComputeVertexCountOff()
    filter.ComputeLengthOff()
    filter.ComputeAreaOff()
    filter.Update()

    ans = filter.GetOutput().GetCellData().GetArray("Volume")
    ans.SetName("CellQuality")
    ans._association = ArrayAssociation.CELL
    # Its tuples are the cells or points of the input dataset.
    ans._set_dataset(dataset)

    return ans

def _surface_normal(dataset):
    from vtkmodules.vtkFiltersCore import vtkPolyDataNormals

    if not dataset:
        raise RuntimeError('Need a dataset to compute surface_normal')

    ds = dataset.NewInstance()
    ds.UnRegister(None)
    ds.CopyStructure(dataset)

    filter = vtkPolyDataNormals()
    filter.SetInputData(ds)
    filter.ComputeCellNormalsOn()
    filter.ComputePointNormalsOff()
    filter.SetFeatureAngle(180)
    filter.SplittingOff()
    filter.ConsistencyOff()
    filter.AutoOrientNormalsOff()
    filter.FlipNormalsOff()
    filter.NonManifoldTraversalOff()
    filter.Update()

    ans = filter.GetOutput().GetCellData().GetNormals()
    ans._association = ArrayAssociation.CELL
    # Its tuples are the cells or points of the input dataset.
    ans._set_dataset(dataset)

    return ans

def _vertex_normal(dataset):
    from vtkmodules.vtkFiltersCore import vtkPolyDataNormals

    if not dataset:
        raise RuntimeError('Need a dataset to compute vertex_normal')

    ds = dataset.NewInstance()
    ds.UnRegister(None)
    ds.CopyStructure(dataset)

    filter = vtkPolyDataNormals()
    filter.SetInputData(ds)
    filter.ComputeCellNormalsOff()
    filter.ComputePointNormalsOn()
    filter.SetFeatureAngle(180)
    filter.SplittingOff()
    filter.ConsistencyOff()
    filter.AutoOrientNormalsOff()
    filter.FlipNormalsOff()
    filter.NonManifoldTraversalOff()
    filter.Update()

    ans = filter.GetOutput().GetPointData().GetNormals()
    ans._association = ArrayAssociation.POINT
    # Its tuples are the cells or points of the input dataset.
    ans._set_dataset(dataset)

    return ans

def _make_vector(ax, ay, az=None):
    if ax is NoneArray or ay is NoneArray:
        return NoneArray

    if len(ax.shape) != 1 or len(ay.shape) != 1 or (az is not None and len(az.shape) != 1):
        raise ValueError("Can only merge 1D arrays")

    if az is None:
        az = numpy.zeros(ax.shape)
    v = numpy.vstack([numpy.asarray(ax), numpy.asarray(ay), numpy.asarray(az)]).transpose().copy()
    vtk_arr = numpy_support.numpy_to_vtk(v)
    if hasattr(ax, '_association'):
        vtk_arr._association = ax._association
    if hasattr(ax, '_set_dataset'):
        ds = ax.dataset if hasattr(ax, 'dataset') else None
        vtk_arr._set_dataset(ds)
    return vtk_arr

# ===========================================================================
# Section 7: Public composite-aware reductions
# ===========================================================================

def sum(array, axis=None, controller=None):
    """Composite + MPI aware sum. Skips ghost points and cells."""
    array = _skip_ghosts(array, axis, _reduction_controller(controller))
    return _global_sum(array, axis, controller)

def _global_sum(array, axis=None, controller=None):
    class SumImpl:
        def op(self):
            return _sum

        reduce_op = 'sum'

        def serial_composite(self, array, axis):
            res = None
            for a in array.arrays:
                if _has_data(a):
                    if res is None:
                        res = _sum(a, axis).astype(numpy.float64)
                    else:
                        res += _sum(a, axis)
            return res

        def default(self):
            return numpy.float64(0)

    return global_func(SumImpl(), array, axis, controller)

def max(array, axis=None, controller=None):
    """Composite + MPI aware max. Skips ghost points and cells."""
    array = _skip_ghosts(array, axis, _reduction_controller(controller), generate=False)
    return _global_max(array, axis, controller)

def _global_max(array, axis=None, controller=None):
    class MaxImpl:
        def op(self):
            return _max

        reduce_op = 'max'

        def serial_composite(self, array, axis):
            res = [_max(a, axis) for a in array.arrays if _has_data(a)]
            if not res:
                return None
            return _max(res, axis=0).astype(numpy.float64)

        def default(self):
            return -numpy.inf

    return global_func(MaxImpl(), array, axis, controller)

def min(array, axis=None, controller=None):
    """Composite + MPI aware min. Skips ghost points and cells."""
    array = _skip_ghosts(array, axis, _reduction_controller(controller), generate=False)
    return _global_min(array, axis, controller)

def _global_min(array, axis=None, controller=None):
    class MinImpl:
        def op(self):
            return _min

        reduce_op = 'min'

        def serial_composite(self, array, axis):
            res = [_min(a, axis) for a in array.arrays if _has_data(a)]
            if not res:
                return None
            return _min(res, axis=0).astype(numpy.float64)

        def default(self):
            return numpy.inf

    return global_func(MinImpl(), array, axis, controller)

def all(array, axis=None, controller=None):
    """Composite + MPI aware all. Skips ghost points and cells."""
    array = _skip_ghosts(array, axis, _reduction_controller(controller), generate=False)
    return _global_all(array, axis, controller)

def _global_all(array, axis=None, controller=None):
    class AllImpl:
        def op(self):
            return _all

        reduce_op = 'and'

        def serial_composite(self, array, axis):
            res = [_all(a, axis) for a in array.arrays if _has_data(a)]
            if not res:
                return None
            return _all(res, axis=0)

        def default(self):
            return True

    return global_func(AllImpl(), array, axis, controller)

def mean(array, axis=None, controller=None, size=None):
    """Composite + MPI aware mean. Skips ghost points and cells."""
    if axis is None or axis == 0:
        array = _skip_ghosts(array, axis, _reduction_controller(controller))
        return _global_mean(array, axis, controller, size)
    else:
        if isinstance(array, VTKPartitionedArray):
            return apply_ufunc(_mean, array, (axis,))
        else:
            return _mean(array, axis)

def _global_mean(array, axis, controller, size=None):
    if size is None:
        size = _global_count(array, axis, controller)
    return _global_sum(array, axis, controller) / size

def var(array, axis=None, controller=None):
    """Composite + MPI aware variance.
    Example:
        >>> import numpy as np
        >>> arr = np.array([[1.0, 2.0, 3.0],
        ...                 [4.0, 5.0, 6.0],
        ...                 [7.0, 8.0, 9.0]])
        >>> var(arr, axis=0)
        array([ 6, 6, 6])
    """
    if axis is None or axis == 0:
        array = _skip_ghosts(array, axis, _reduction_controller(controller))
        size = _global_count(array, axis, controller)
        center = _global_mean(array, axis, controller, size)
        if axis == 0 and center is not NoneArray:
            # One mean per component, broadcast along the tuples. As a 1-D
            # array it would be taken as one value per tuple by any block
            # that happens to have as many tuples as components.
            center = numpy.reshape(center, (1,) + numpy.shape(center))
        tmp = array - center
        return _global_sum(tmp * tmp, axis, controller) / size
    else:
        if isinstance(array, VTKPartitionedArray):
            return apply_ufunc(_var, array, (axis,))
        else:
            return _var(array, axis)

def std(array, axis=None, controller=None):
    """Composite + MPI aware standard deviation."""
    return numpy.sqrt(var(array, axis, controller))

# ===========================================================================
# Section 8: Public composite-aware VTK algorithms
# ===========================================================================

curl = _make_dsfunc(_curl)
gradient = _make_dsfunc(_gradient)
divergence = _make_dsfunc(_divergence)
laplacian = _make_dsfunc(_laplacian)
strain = _make_dsfunc(_strain)
vorticity = _make_dsfunc(_vorticity)

area = _make_dsfunc2(_area)
aspect = _make_dsfunc2(_aspect)
aspect_gamma = _make_dsfunc2(_aspect_gamma)
condition = _make_dsfunc2(_condition)
diagonal = _make_dsfunc2(_diagonal)
jacobian = _make_dsfunc2(_jacobian)
max_angle = _make_dsfunc2(_max_angle)
min_angle = _make_dsfunc2(_min_angle)
shear = _make_dsfunc2(_shear)
skew = _make_dsfunc2(_skew)
volume = _make_dsfunc2(_volume)

det = _make_ufunc(_det)
determinant = det
eigenvalue = _make_ufunc(_eigenvalue)
eigenvector = _make_ufunc(_eigenvector)
inv = _make_ufunc(_inv)
inverse = inv
trace = _make_ufunc(_trace)

cross = _make_dfunc(_cross)
dot = _make_dfunc(_dot)
matmul = _make_dfunc(_matmul)

mag = _make_ufunc(_mag)
norm = _make_ufunc(_norm)

surface_normal = _make_dsfunc2(_surface_normal)
vertex_normal = _make_dsfunc2(_vertex_normal)

# ===========================================================================
# Section 9: Public utility functions
# ===========================================================================

def make_vector(arrayx, arrayy, arrayz=None):
    """Composite-aware vector construction from 2 or 3 scalar arrays."""
    if isinstance(arrayx, VTKPartitionedArray) and isinstance(arrayy, VTKPartitionedArray) and \
       (isinstance(arrayz, VTKPartitionedArray) or arrayz is None):
        res = []
        if arrayz is None:
            for ax, ay in zip(arrayx.arrays, arrayy.arrays):
                if ax is not NoneArray and ay is not NoneArray:
                    res.append(_make_vector(ax, ay))
                else:
                    res.append(NoneArray)
        else:
            for ax, ay, az in zip(arrayx.arrays, arrayy.arrays, arrayz.arrays):
                if ax is not NoneArray and ay is not NoneArray and az is not NoneArray:
                    res.append(_make_vector(ax, ay, az))
                else:
                    res.append(NoneArray)
        return VTKPartitionedArray(res, dataset=arrayx.dataset)
    else:
        return _make_vector(arrayx, arrayy, arrayz)

def make_mask_from_NaNs(array, ghost_array=NoneArray, is_cell=False):
    """Create a ghost array from NaN values."""
    from ..vtkCommonDataModel import vtkDataSetAttributes
    if is_cell:
        mask_value = vtkDataSetAttributes.HIDDENCELL
    else:
        mask_value = vtkDataSetAttributes.HIDDENPOINT

    isnan = _make_ufunc(numpy.isnan)
    mask = isnan(array).astype(numpy.uint8) * mask_value
    if ghost_array is NoneArray:
        return mask
    return apply_dfunc(numpy.bitwise_or, mask, ghost_array)

def make_point_mask_from_NaNs(dataset, array):
    """Create a ghost array for point data with NaN values."""
    from ..vtkCommonDataModel import vtkDataSetAttributes
    ghosts = dataset.point_data[vtkDataSetAttributes.GhostArrayName()]
    return make_mask_from_NaNs(array, ghosts)

def make_cell_mask_from_NaNs(dataset, array):
    """Create a ghost array for cell data with NaN values."""
    from ..vtkCommonDataModel import vtkDataSetAttributes
    ghosts = dataset.cell_data[vtkDataSetAttributes.GhostArrayName()]
    return make_mask_from_NaNs(array, ghosts, True)

# ===========================================================================
# Section 10: Per-block operations
# ===========================================================================

def _global_per_block(impl, array, axis=None, controller=None):
    # The result is marked as per-block results, so that operators pair it
    # with a partitioned array block by block, not tuple by tuple.
    if axis is not None and axis > 0:
        return impl.op()(array, axis=axis, controller=controller)
    try:
        dataset = array.dataset
    except AttributeError:
        dataset = None
    if not isinstance(array, VTKPartitionedArray) and (isinstance(array, numpy.ndarray) or hasattr(array, '__array__')):
        from ..vtkCommonDataModel import vtkPartitionedDataSetCollection
        array = VTKPartitionedArray([array])
        ds = vtkPartitionedDataSetCollection()
        ds.SetPartition(0, 0, dataset)
        dataset = ds
    # A block with no values gets NoneArray, like a block without the array.
    # The ghosts that a block's ghost array marks don't count. The points
    # that blocks share aren't marked here: which block counts such a point
    # is arbitrary, and a per-block value should describe the whole block.
    op2 = impl.op2()
    blocks, masks = _ghost_masks(array, None, generate=False, per_block=True)
    blocks = _apply_ghost_masks(blocks, masks)
    results = [op2(a, axis) if _has_data(a) else NoneArray for a in blocks]
    controller = _mpi_controller(controller)
    if controller is not None:
        res = NoneArray
        for res in results:
            if res is not NoneArray:
                break

        max_dims, size = _reduce_dims(res, controller)

        if size == 0:
            return NoneArray

        ids = []
        lmax_id = numpy.int32(0)
        if dataset is not None:
            it = dataset.NewIterator()
            it.UnRegister(None)
            it.SetSkipEmptyNodes(False)
            while not it.IsDoneWithTraversal():
                _id = it.GetCurrentFlatIndex()
                lmax_id = numpy.max((lmax_id, _id)).astype(numpy.int32)
                if it.GetCurrentDataObject() is not None:
                    ids.append(_id)
                it.GoToNextItem()
        max_id = _allreduce(controller, lmax_id, 'max')

        has_ids = numpy.zeros(max_id + 1, dtype=numpy.int32)
        for _id in ids:
            has_ids[_id] = 1
        id_count = _allreduce(controller, has_ids, 'sum')

        if numpy.all(id_count <= 1):
            return _mark_per_block(VTKPartitionedArray(results, dataset=dataset))

        reduce_ids = []
        for _id in range(len(id_count)):
            if id_count[_id] > 1:
                reduce_ids.append(_id)

        to_reduce = len(reduce_ids)
        if to_reduce == 0:
            return _mark_per_block(VTKPartitionedArray(results, dataset=dataset))

        lresults = numpy.empty(size * to_reduce)
        lresults.fill(impl.default())

        if dataset is not None:
            it = dataset.NewIterator()
            it.UnRegister(None)
            ids = []
            while not it.IsDoneWithTraversal():
                ids.append(it.GetCurrentFlatIndex())
                it.GoToNextItem()

        for _id, _res in zip(ids, results):
            success = True
            try:
                loc = reduce_ids.index(_id)
            except ValueError:
                success = False
            if success:
                if _res is not NoneArray:
                    lresults[loc * size:(loc + 1) * size] = _res.flatten()

        rresults = _allreduce(controller, lresults, impl.reduce_op)

        if array is NoneArray:
            return NoneArray

        for i in range(to_reduce):
            _id = reduce_ids[i]
            success = True
            try:
                loc = ids.index(_id)
            except ValueError:
                success = False
            if success:
                if size == 1:
                    results[loc] = numpy.array(rresults[i])
                else:
                    results[loc] = rresults[i * size:(i + 1) * size].reshape(max_dims)

    return _mark_per_block(VTKPartitionedArray(results, dataset=dataset))

def sum_per_block(array, axis=None, controller=None):
    """Per-block sum with MPI support."""
    class SumPerBlockImpl:
        def op(self):
            return sum

        def op2(self):
            return _sum

        reduce_op = 'sum'

        def default(self):
            return numpy.float64(0)

    return _global_per_block(SumPerBlockImpl(), array, axis, controller)

def count_per_block(array, axis=None, controller=None):
    """Per-block count with MPI support."""
    if axis is not None and axis > 0:
        raise ValueError("Only axis=None and axis=0 are supported for count")

    class CountPerBlockImpl:
        def op(self):
            return array_count

        def op2(self):
            return _local_array_count

        reduce_op = 'sum'

        def default(self):
            return numpy.float64(0)

    return _global_per_block(CountPerBlockImpl(), array, axis, controller)

def mean_per_block(array, axis=None, controller=None):
    """Per-block mean with MPI support."""
    if axis is None or axis == 0:
        return sum_per_block(array, axis, controller) / count_per_block(array, axis, controller)
    else:
        return sum(array, axis, controller)

def max_per_block(array, axis=None, controller=None):
    """Per-block max with MPI support."""
    class MaxPerBlockImpl:
        def op(self):
            return max

        def op2(self):
            return _max

        reduce_op = 'max'

        def default(self):
            return -numpy.inf

    return _global_per_block(MaxPerBlockImpl(), array, axis, controller)

def min_per_block(array, axis=None, controller=None):
    """Per-block min with MPI support."""
    class MinPerBlockImpl:
        def op(self):
            return min

        def op2(self):
            return _min

        reduce_op = 'min'

        def default(self):
            return numpy.inf

    return _global_per_block(MinPerBlockImpl(), array, axis, controller)

# ===========================================================================
# Section 11: Dataset utility
# ===========================================================================

def unstructured_from_composite_arrays(points, arrays, controller=None):
    """Create a vtkUnstructuredGrid from VTKPartitionedArrays."""
    try:
        dataset = points.dataset
    except AttributeError:
        dataset = None

    if points is NoneArray:
        cpts = []
    else:
        cpts = points.arrays

    # A rank without blocks gets points with no dataset from the per-block
    # functions. It must still take part in the reductions below.
    if dataset is None and any(pt is not NoneArray for pt in cpts):
        raise ValueError("Expecting a points arrays with an associated dataset.")

    ids = []
    if dataset is not None:
        it = dataset.NewIterator()
        it.UnRegister(None)
        while not it.IsDoneWithTraversal():
            ids.append(it.GetCurrentFlatIndex())
            it.GoToNextItem()

    # Which blocks this rank adds a point for. A block can be on more than
    # one rank; the lowest rank that has it adds its point.
    mine = [pt is not NoneArray for pt in cpts]
    controller = _mpi_controller(controller)
    if controller is not None:
        rank = controller.GetLocalProcessId()

        lmax_id = numpy.int32(0)
        if dataset is not None:
            it = dataset.NewIterator()
            it.UnRegister(None)
            it.SetSkipEmptyNodes(False)
            while not it.IsDoneWithTraversal():
                _id = it.GetCurrentFlatIndex()
                lmax_id = numpy.max((lmax_id, _id)).astype(numpy.int32)
                it.GoToNextItem()
        max_id = _allreduce(controller, lmax_id, 'max')

        lownership = numpy.empty(max_id + 1, dtype=numpy.int32)
        lownership.fill(numpy.iinfo(numpy.int32).max)
        for _id, pt in zip(ids, cpts):
            if pt is not NoneArray:
                lownership[_id] = rank
        ownership = _allreduce(controller, lownership, 'min')
        mine = [ownership[_id] == rank for _id in ids]

    from ..vtkCommonDataModel import vtkUnstructuredGrid
    from ..vtkCommonCore import vtkDoubleArray, vtkPoints
    ugrid = vtkUnstructuredGrid()
    da = vtkDoubleArray()
    da.SetNumberOfComponents(3)
    pts = vtkPoints()
    pts.SetData(da)
    for pt, keep in zip(cpts, mine):
        if keep:
            pts.InsertNextPoint(tuple(pt))
    ugrid.SetPoints(pts)

    for ca, name in arrays:
        blocks = [] if ca is NoneArray else list(ca.arrays)
        # The number of components comes from a block that has the
        # attribute. Every rank adds the array with the same number of
        # components, even a rank that adds no points.
        ncomps = 0
        for a in blocks:
            if a is not NoneArray:
                ncomps = int(numpy.size(a))
                break
        if controller is not None:
            ncomps = int(_allreduce(controller, numpy.int32(ncomps), 'max'))
        if ncomps == 0:
            continue
        da = vtkDoubleArray()
        da.SetNumberOfComponents(ncomps)
        da.SetName(name)
        for i, keep in enumerate(mine):
            if keep:
                a = blocks[i] if i < len(blocks) else NoneArray
                if a is NoneArray:
                    # Keep the attribute aligned with the points.
                    da.InsertNextTuple([numpy.nan] * ncomps)
                else:
                    da.InsertNextTuple([float(v) for v in numpy.ravel(a)])
        ugrid.GetPointData().AddArray(da)
    return ugrid
