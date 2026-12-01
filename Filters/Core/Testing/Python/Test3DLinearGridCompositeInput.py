#!/usr/bin/env python
from vtkmodules.vtkCommonDataModel import (
    vtkCompositeDataSet,
    vtkDataAssembly,
    vtkMultiBlockDataSet,
    vtkPartitionedDataSetCollection,
    vtkPlane,
    vtkSphere,
)
from vtkmodules.vtkFiltersCore import (
    vtk3DLinearGridCrinkleExtractor,
    vtk3DLinearGridPlaneCutter,
    vtkAppendFilter,
)
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkImagingCore import vtkRTAnalyticSource

# The pipeline runs both filters on each unstructured grid of a composite
# input, so the output keeps the type and structure of the input.


def make_grid():
    source = vtkRTAnalyticSource()
    source.SetWholeExtent(-5, 5, -5, 5, -5, 5)
    append = vtkAppendFilter()
    append.SetInputConnection(source.GetOutputPort())
    append.Update()
    return append.GetOutput()


def make_polydata():
    source = vtkSphereSource()
    source.Update()
    return source.GetOutput()


def make_multiblock():
    mb = vtkMultiBlockDataSet()
    mb.SetBlock(0, make_grid())
    mb.GetMetaData(0).Set(vtkCompositeDataSet.NAME(), "grid")
    mb.SetBlock(1, make_polydata())
    mb.GetMetaData(1).Set(vtkCompositeDataSet.NAME(), "surface")
    return mb


def make_collection():
    pdc = vtkPartitionedDataSetCollection()
    pdc.SetPartition(0, 0, make_grid())
    pdc.SetPartition(1, 0, make_polydata())
    assembly = vtkDataAssembly()
    assembly.AddDataSetIndex(assembly.AddNode("grid"), 0)
    assembly.AddDataSetIndex(assembly.AddNode("surface"), 1)
    pdc.SetDataAssembly(assembly)
    return pdc


def make_cutter():
    plane = vtkPlane()
    plane.SetNormal(1, 1, 1)
    cutter = vtk3DLinearGridPlaneCutter()
    cutter.SetPlane(plane)
    return cutter


def make_extractor():
    sphere = vtkSphere()
    sphere.SetRadius(3)
    extractor = vtk3DLinearGridCrinkleExtractor()
    extractor.SetImplicitFunction(sphere)
    return extractor


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_multiblock(name, output, leaf_class):
    check(output.IsA("vtkMultiBlockDataSet"), f"{name}: MB input gave {output.GetClassName()}")
    count = output.GetNumberOfBlocks()
    check(count == 2, f"{name}: MB output has {count} blocks")
    grid = output.GetBlock(0)
    check(grid is not None and grid.IsA(leaf_class), f"{name}: MB grid block is {grid}")
    check(grid.GetNumberOfCells() > 0, f"{name}: MB grid block is empty")
    other = output.GetBlock(1)
    check(
        other is not None and other.GetNumberOfCells() == 0,
        f"{name}: MB non-grid block is {other}",
    )
    names = [output.GetMetaData(i).Get(vtkCompositeDataSet.NAME()) for i in range(2)]
    check(names == ["grid", "surface"], f"{name}: MB block names are {names}")


def check_collection(name, output, leaf_class):
    check(
        output.IsA("vtkPartitionedDataSetCollection"),
        f"{name}: PDC input gave {output.GetClassName()}",
    )
    count = output.GetNumberOfPartitionedDataSets()
    check(count == 2, f"{name}: PDC output has {count} partitioned datasets")
    grid = output.GetPartition(0, 0)
    check(grid is not None and grid.IsA(leaf_class), f"{name}: PDC grid partition is {grid}")
    check(grid.GetNumberOfCells() > 0, f"{name}: PDC grid partition is empty")
    other = output.GetPartition(1, 0)
    check(
        other is not None and other.GetNumberOfCells() == 0,
        f"{name}: PDC non-grid partition is {other}",
    )
    assembly = output.GetDataAssembly()
    check(assembly is not None, f"{name}: PDC output lost its assembly")
    children = assembly.GetChildNodes(assembly.GetRootNode(), False)
    names = [assembly.GetNodeName(node) for node in children]
    check(names == ["grid", "surface"], f"{name}: PDC assembly nodes are {names}")


for name, make_filter, leaf_class in [
    ("vtk3DLinearGridPlaneCutter", make_cutter, "vtkPolyData"),
    ("vtk3DLinearGridCrinkleExtractor", make_extractor, "vtkUnstructuredGrid"),
]:
    f = make_filter()
    f.SetInputData(make_multiblock())
    f.Update()
    check_multiblock(name, f.GetOutputDataObject(0), leaf_class)

    f = make_filter()
    f.SetInputData(make_collection())
    f.Update()
    check_collection(name, f.GetOutputDataObject(0), leaf_class)
