#!/usr/bin/env python

# This tests extracting an AMR level with vtkExtractBlockUsingDataAssembly

from vtkmodules.vtkFiltersExtraction import vtkExtractBlockUsingDataAssembly
from vtkmodules.vtkIOAMR import vtkAMREnzoReader
from vtkmodules.test import Testing
from vtkmodules.util.misc import vtkGetDataRoot

VTK_DATA_ROOT = vtkGetDataRoot()

class TestAMRExtractLevel(Testing.vtkTest):
  def testAMR(self):
    filename= VTK_DATA_ROOT +"/Data/AMR/Enzo/DD0010/moving7_0010.hierarchy"
    level = 1

    reader = vtkAMREnzoReader()
    reader.SetFileName(filename)
    reader.SetMaxLevel(10)
    reader.SetCellArrayStatus("TotalEnergy",1)

    filter = vtkExtractBlockUsingDataAssembly()
    filter.AddSelector("/Root/Level%d" % level)

    filter.SetInputConnection(reader.GetOutputPort())
    filter.Update()

    amr  = reader.GetOutputDataObject(0)
    out = filter.GetOutputDataObject(0)
    self.assertEqual(out.GetNumberOfPartitionedDataSets(), 1)
    self.assertEqual(out.GetNumberOfPartitions(0), amr.GetNumberOfBlocks(level))

    # Only the blocks of the selected level are loaded
    for l in range(amr.GetNumberOfLevels()):
      for i in range(amr.GetNumberOfBlocks(l)):
        loaded = amr.GetDataSetAsCartesianGrid(l, i) is not None
        self.assertEqual(loaded, l == level, "level %d, block %d" % (l, i))

if __name__ == "__main__":
    Testing.main([(TestAMRExtractLevel, 'test')])
