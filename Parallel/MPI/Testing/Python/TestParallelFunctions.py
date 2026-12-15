"""Test the MPI reductions in vtkmodules.util.functions.

Every rank holds part of the data. The reductions must give the result for
the data on all ranks, without needing mpi4py. Every rank can rebuild the
data of every other rank, so the expected results come from plain numpy.

The pieces of the image share the points on their boundaries, and the
reductions count each of them once, so their results are those of the whole
image.
"""
import sys
import warnings

try:
    import numpy
except ImportError:
    print("This test requires numpy!")
    from vtkmodules.test import Testing
    Testing.skip()

from vtkmodules.vtkCommonCore import vtkIntArray
from vtkmodules.vtkCommonDataModel import (
    vtkImageData,
    vtkMultiBlockDataSet,
    vtkPartitionedDataSet,
    vtkStructuredGrid,
)
from vtkmodules.vtkImagingCore import vtkRTAnalyticSource
from vtkmodules.vtkParallelCore import (
    vtkCommunicator,
    vtkDummyController,
    vtkMultiProcessController,
)
from vtkmodules.numpy_interface.utils import NoneArray
from vtkmodules.numpy_interface.vtk_partitioned_array import VTKPartitionedArray
from vtkmodules.util import functions

controller = vtkMultiProcessController.GetGlobalController()
rank = controller.GetLocalProcessId()
nranks = controller.GetNumberOfProcesses()

failures = []


def check(label, value, expected, rtol=1e-10):
    if value is NoneArray or expected is NoneArray:
        ok = value is expected
    else:
        value = numpy.asarray(value, dtype=numpy.float64)
        expected = numpy.asarray(expected, dtype=numpy.float64)
        ok = value.shape == expected.shape and numpy.allclose(
            value, expected, rtol=rtol, atol=0)
    if not ok:
        failures.append(label)
        print(f"rank {rank}: {label}: got {value!r}, expected {expected!r}")


def piece(i, npieces):
    """Piece i of a small RTAnalytic image, with a 3-component array added."""
    source = vtkRTAnalyticSource(whole_extent=(0, 15, 0, 15, 0, 15))
    source.UpdatePiece(i, npieces, 0)
    image = source.GetOutput()
    # In float64, so that the order of the sums doesn't matter.
    rt = numpy.asarray(image.point_data["RTData"], dtype=numpy.float64)
    image.point_data["RTData"] = rt
    image.point_data["vec"] = numpy.column_stack((rt, -rt, rt * rt / 100.0))
    return image


def values(image, name):
    return numpy.asarray(image.point_data[name], dtype=numpy.float64)


def check_reductions(label, local, whole):
    """Compare the reductions of `local` with numpy on `whole`."""
    for axis in (None, 0):
        tag = f"{label} axis={axis}"
        if local is NoneArray:
            expected = lambda f: NoneArray
        else:
            expected = lambda f: f(whole, axis=axis)
        check(f"{tag} sum", functions.sum(local, axis=axis), expected(numpy.sum))
        check(f"{tag} min", functions.min(local, axis=axis), expected(numpy.min))
        check(f"{tag} max", functions.max(local, axis=axis), expected(numpy.max))
        check(f"{tag} mean", functions.mean(local, axis=axis), expected(numpy.mean))
        check(f"{tag} var", functions.var(local, axis=axis), expected(numpy.var), 1e-8)
        check(f"{tag} std", functions.std(local, axis=axis), expected(numpy.std), 1e-8)


# One piece per rank.
images = [piece(i, nranks) for i in range(nranks)]
for name in ("RTData", "vec"):
    whole = values(piece(0, 1), name)
    check_reductions(f"{name} one piece per rank",
                     images[rank].point_data[name], whole)

    # A dummy controller turns the reductions local.
    local = values(images[rank], name)
    check(f"{name} dummy controller sum",
          functions.sum(images[rank].point_data[name], controller=vtkDummyController()),
          numpy.sum(local))

rtdata = images[rank].point_data["RTData"]
whole = numpy.concatenate([values(im, "RTData") for im in images])
threshold = numpy.median(whole)
check("all, true on every rank", functions.all(rtdata > whole.min() - 1), 1)
check("all, false on one rank", functions.all(rtdata > threshold),
      numpy.all(whole > threshold))

# An MPI cache entry describes all participating pieces in this communicator.
strip = vtkImageData()
strip.SetExtent(2*rank, 2*rank + 2, 0, 2, 0, 2)
strip.point_data["v"] = numpy.ones(27)
a = strip.point_data["v"]
check("strip across world", functions.sum(a), (2*nranks + 1)*9)
group = controller.PartitionController(rank % 2, rank)
check("disjoint strips in subgroup", functions.sum(a, controller=group),
      27*group.GetNumberOfProcesses())
check("world after subgroup", functions.sum(a), (2*nranks + 1)*9)

# Mark the copy opposite to the generator's default choice on one face.
# Boundary points on the remaining faces still need ownership discovery.
ghosts = numpy.zeros(27, dtype=numpy.uint8)
if rank == 0:
    ghosts[2::3] = 1
strip.point_data['vtkGhostType'] = ghosts
strip.point_data['v'] = numpy.where(ghosts, 1000, 1)
if nranks > 1:
    check("partly marked MPI interfaces", functions.sum(strip.point_data['v']),
          (2*nranks + 1)*9)

# Mixed types must fail on every rank, including ranks with no local piece.
if nranks >= 2:
    if rank == 0:
        mixed = strip.point_data["v"]
    elif rank == 1:
        grid = vtkStructuredGrid()
        grid.SetExtent(strip.GetExtent())
        grid.SetPoints(strip.GetPoints())
        grid.point_data["v"] = numpy.ones(27)
        mixed = grid.point_data["v"]
    else:
        mixed = NoneArray
    try:
        functions.sum(mixed)
    except ValueError as exc:
        check("mixed mesh exception", "same dataset type" in str(exc), True)
    else:
        check("mixed mesh must fail", False, True)

# All the data on rank 0, none on the others.
if rank == 0:
    full = piece(0, 1)
    local = full.point_data["vec"]
else:
    local = NoneArray
check_reductions("vec on rank 0 only", local, values(piece(0, 1), "vec"))

# Partitioned arrays whose blocks are all empty on the ranks other than 0.
blocks = [values(p, "RTData") for p in images]
if rank == 0:
    local = VTKPartitionedArray(blocks)
else:
    local = VTKPartitionedArray([NoneArray, NoneArray])
whole = numpy.concatenate(blocks)
check("empty blocks off rank 0 sum", functions.sum(local), numpy.sum(whole))
check("empty blocks off rank 0 min", functions.min(local), numpy.min(whole))
check("empty blocks off rank 0 max", functions.max(local), numpy.max(whole))
check("empty blocks off rank 0 all", functions.all(local), numpy.all(whole))

# The same with the legacy algorithms module.
from vtkmodules.numpy_interface import algorithms, dataset_adapter as dsa
if rank == 0:
    legacy = dsa.VTKCompositeDataArray(blocks)
else:
    legacy = dsa.VTKCompositeDataArray([dsa.NoneArray, dsa.NoneArray])
with warnings.catch_warnings():
    warnings.simplefilter("ignore", DeprecationWarning)
    for op in ("sum", "min", "max", "all"):
        check(f"legacy empty blocks off rank 0 {op}",
              getattr(algorithms, op)(legacy), getattr(numpy, op)(whole))

# An infinite extremum on rank 0 stays infinite.
if rank == 0:
    inf = VTKPartitionedArray([numpy.array([numpy.inf])])
    ninf = VTKPartitionedArray([numpy.array([-numpy.inf])])
else:
    inf = ninf = VTKPartitionedArray([NoneArray])
check("min of +inf", functions.min(inf), numpy.inf)
check("max of -inf", functions.max(ninf), -numpy.inf)

# Two partitions per rank.
parts = [piece(i, 2 * nranks) for i in range(2 * nranks)]
pds = vtkPartitionedDataSet()
for j in range(2):
    pds.SetPartition(j, parts[2 * rank + j])
for name in ("RTData", "vec"):
    whole = values(piece(0, 1), name)
    check_reductions(f"{name} two partitions per rank", pds.point_data[name], whole)

# An empty filter output keeps its arrays, with zero tuples. Rank 0 has all
# the data, the other ranks have such an empty piece.
def empty_piece():
    image = vtkImageData()
    image.point_data["RTData"] = numpy.empty((0,))
    image.point_data["vec"] = numpy.empty((0, 3))
    return image


full = piece(0, 1)
mine_piece = full if rank == 0 else empty_piece()
for name in ("RTData", "vec"):
    whole = values(full, name)
    check_reductions(f"{name} empty pieces off rank 0",
                     mine_piece.point_data[name], whole)
    epds = vtkPartitionedDataSet()
    epds.SetPartition(0, empty_piece())
    if rank == 0:
        epds.SetPartition(1, full)
    check_reductions(f"{name} empty partitions off rank 0",
                     epds.point_data[name], whole)
rt = values(full, "RTData")
check("all with empty pieces off rank 0, true",
      functions.all(mine_piece.point_data["RTData"] > rt.min() - 1), 1)
check("all with empty pieces off rank 0, false",
      functions.all(mine_piece.point_data["RTData"] > numpy.median(rt)), 0)

eblocks = [values(full, "RTData")] if rank == 0 else [numpy.empty((0,))]
with warnings.catch_warnings():
    warnings.simplefilter("ignore", DeprecationWarning)
    for op in ("sum", "min", "max", "all"):
        check(f"legacy empty partitions off rank 0 {op}",
              getattr(algorithms, op)(dsa.VTKCompositeDataArray(eblocks)),
              getattr(numpy, op)(values(full, "RTData")))

# One block on every rank, empty on all but rank 0.
emb = vtkMultiBlockDataSet()
emb.SetNumberOfBlocks(1)
emb.SetBlock(0, mine_piece)
for name in ("RTData", "vec"):
    whole = values(full, name)
    array = emb.point_data[name]
    for axis in (None, 0):
        tag = f"{name} block empty off rank 0 axis={axis}"
        for op, f in (("sum", numpy.sum), ("min", numpy.min),
                      ("max", numpy.max), ("mean", numpy.mean)):
            result = getattr(functions, f"{op}_per_block")(array, axis=axis)
            check(f"{tag} {op}", result.arrays[0], f(whole, axis=axis))

# Per-block reductions. Block b is on ranks b % nranks and (b + 1) % nranks,
# with values that depend on the rank, so the blocks on more than one rank
# need reducing across ranks.
nblocks = 2 * nranks + 1
base = values(piece(0, 1), "RTData")


def block_values(b, r):
    return base + 1000.0 * b + r


def owners(b):
    return sorted({b % nranks, (b + 1) % nranks})


mb = vtkMultiBlockDataSet()
mb.SetNumberOfBlocks(nblocks)
mine = [b for b in range(nblocks) if rank in owners(b)]
for b in mine:
    image = piece(0, 1)
    v = block_values(b, rank)
    image.point_data["x"] = v
    image.point_data["xyz"] = numpy.column_stack((v, 2 * v, 3 * v))
    mb.SetBlock(b, image)

def whole_block(b, ncomp):
    """The values of block b on all the ranks that have it."""
    v = numpy.concatenate([block_values(b, r) for r in owners(b)])
    if ncomp == 1:
        return v
    return numpy.column_stack((v, 2 * v, 3 * v))


for name, ncomp in (("x", 1), ("xyz", 3)):
    array = mb.point_data[name]
    for axis in (None, 0):
        tag = f"{name} per block axis={axis}"
        results = {
            "sum": (functions.sum_per_block(array, axis=axis), numpy.sum),
            "min": (functions.min_per_block(array, axis=axis), numpy.min),
            "max": (functions.max_per_block(array, axis=axis), numpy.max),
            "mean": (functions.mean_per_block(array, axis=axis), numpy.mean),
        }
        for op, (result, f) in results.items():
            for i, b in enumerate(mine):
                check(f"{tag} {op} block {b}", result.arrays[i],
                      f(whole_block(b, ncomp), axis=axis))
        counts = functions.count_per_block(array, axis=axis)
        for i, b in enumerate(mine):
            whole = whole_block(b, ncomp)
            check(f"{tag} count block {b}", counts.arrays[i],
                  whole.shape[0] if axis == 0 else whole.size)

# unstructured_from_composite_arrays keeps one point per block, on the lowest
# rank that has the block.
means = functions.mean_per_block(mb.point_data["xyz"], axis=0)
xmeans = functions.mean_per_block(mb.point_data["x"], axis=0)
ugrid = functions.unstructured_from_composite_arrays(
    means, [(means, "mean"), (xmeans, "x")])
kept = [b for b in mine if owners(b)[0] == rank]
check("unstructured_from_composite_arrays points", ugrid.GetNumberOfPoints(), len(kept))
# Every rank has the attributes, with one tuple per point, even a rank
# that keeps no points.
for name, ncomp in (("mean", 3), ("x", 1)):
    attribute = ugrid.GetPointData().GetArray(name)
    if attribute is None:
        check(f"unstructured_from_composite_arrays has {name}", 0, 1)
        continue
    check(f"unstructured_from_composite_arrays {name} shape",
          (attribute.GetNumberOfTuples(), attribute.GetNumberOfComponents()),
          (len(kept), ncomp))
    if kept and attribute.GetNumberOfTuples() == len(kept):
        expected = numpy.array([numpy.mean(whole_block(b, ncomp), axis=0)
                                for b in kept]).reshape(len(kept), ncomp)
        got = numpy.array([attribute.GetTuple(i) for i in range(len(kept))])
        check(f"unstructured_from_composite_arrays {name}", got, expected)

# A block without the arrays, before one with them.
sparse = vtkMultiBlockDataSet()
sparse.SetNumberOfBlocks(2)
sparse.SetBlock(0, piece(0, 1))
with_arrays = piece(0, 1)
with_arrays.point_data["p"] = numpy.ones((with_arrays.GetNumberOfPoints(), 3))
with_arrays.point_data["v"] = numpy.full((with_arrays.GetNumberOfPoints(), 2), 5.0)
sparse.SetBlock(1, with_arrays)
local = vtkDummyController()
p = functions.mean_per_block(sparse.point_data["p"], axis=0, controller=local)
v = functions.mean_per_block(sparse.point_data["v"], axis=0, controller=local)
ugrid = functions.unstructured_from_composite_arrays(p, [(v, "v")], controller=local)
attribute = ugrid.GetPointData().GetArray("v")
check("sparse blocks points", ugrid.GetNumberOfPoints(), 1)
check("sparse blocks attribute",
      attribute.GetTuple(0) if attribute and attribute.GetNumberOfTuples() else NoneArray,
      [5.0, 5.0])

# More ranks than blocks: only rank 0 has a block.
fewer = vtkMultiBlockDataSet()
if rank == 0:
    fewer.SetNumberOfBlocks(1)
    fewer.SetBlock(0, mb.GetBlock(mine[0]))
fmeans = functions.mean_per_block(fewer.point_data["xyz"], axis=0)
ugrid = functions.unstructured_from_composite_arrays(fmeans, [(fmeans, "mean")])
check("more ranks than blocks points", ugrid.GetNumberOfPoints(),
      1 if rank == 0 else 0)
attribute = ugrid.GetPointData().GetArray("mean")
check("more ranks than blocks attribute components",
      attribute.GetNumberOfComponents() if attribute else 0, 3)

# Without data on any rank, the reductions give NoneArray, in serial and in
# parallel alike.
nodata = VTKPartitionedArray([NoneArray, NoneArray])
legacy_nodata = dsa.VTKCompositeDataArray([dsa.NoneArray, dsa.NoneArray])
for tag, ctrl in (("serial", vtkDummyController()), ("parallel", None)):
    for op in ("sum", "min", "max", "all", "mean", "var", "std"):
        check(f"no data {tag} {op}",
              getattr(functions, op)(nodata, controller=ctrl), NoneArray)
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", DeprecationWarning)
        for op in ("sum", "min", "max", "all", "mean"):
            result = getattr(algorithms, op)(legacy_nodata, controller=ctrl)
            if result is not dsa.NoneArray:
                failures.append(f"legacy no data {tag} {op}")
                print(f"rank {rank}: legacy no data {tag} {op}: got {result!r}")

nfailed = vtkIntArray()
nfailed.InsertNextValue(len(failures))
total = vtkIntArray()
controller.AllReduce(nfailed, total, vtkCommunicator.SUM_OP)
if total.GetValue(0):
    if rank == 0:
        print(f"{total.GetValue(0)} checks failed")
    sys.exit(1)
if rank == 0:
    print("all checks passed")
