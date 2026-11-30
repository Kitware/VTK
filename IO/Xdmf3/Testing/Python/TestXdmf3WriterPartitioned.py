"""
Test that vtkXdmf3Writer writes a vtkPartitionedDataSetCollection with its
names and partitions. vtkXdmf3Reader does not read the names of grid
collections, so the names are checked in the written file.
"""

import os
import sys

from vtkmodules.vtkCommonDataModel import (
    vtkCompositeDataSet,
    vtkDataObjectTreeIterator,
    vtkImageData,
    vtkPartitionedDataSetCollection,
)
from vtkmodules.vtkIOXdmf3 import vtkXdmf3Reader, vtkXdmf3Writer
from vtkmodules.util.misc import vtkGetTempDir


def make_image(size):
    image = vtkImageData()
    image.SetDimensions(size, size, size)
    return image


pdc = vtkPartitionedDataSetCollection()
pdc.SetPartition(0, 0, make_image(2))
pdc.SetPartition(1, 0, make_image(2))
pdc.SetPartition(1, 1, make_image(3))
pdc.GetMetaData(0).Set(vtkCompositeDataSet.NAME(), "first")
pdc.GetMetaData(1).Set(vtkCompositeDataSet.NAME(), "second")

fileName = os.path.join(vtkGetTempDir(), "TestXdmf3WriterPartitioned.xmf")
writer = vtkXdmf3Writer()
writer.SetFileName(fileName)
writer.SetInputData(pdc)
writer.Write()

reader = vtkXdmf3Reader()
reader.SetFileName(fileName)
reader.Update()
output = reader.GetOutputDataObject(0)

with open(fileName) as f:
    content = f.read()
for name in ("first", "second"):
    if 'Name="%s"' % name not in content:
        print("Missing block name", name, "in", fileName)
        sys.exit(1)

leaves = 0
it = vtkDataObjectTreeIterator()
it.SetDataSet(output)
it.InitTraversal()
while not it.IsDoneWithTraversal():
    leaves += 1
    it.GoToNextItem()

if leaves != 3:
    print("Expected 3 partitions, got", leaves)
    sys.exit(1)
if output.GetNumberOfPoints() != pdc.GetNumberOfPoints():
    print("Expected", pdc.GetNumberOfPoints(), "points, got", output.GetNumberOfPoints())
    sys.exit(1)
