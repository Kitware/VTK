#!/usr/bin/env python
"""A reader re-executes when the arrays to load change: vtkAVSucdReader's
Set...ArrayStatus() used to change its selections without marking it
modified, so a second update read nothing new. Filling in the names it finds
in the file must not make it read twice."""

from vtkmodules.vtkCommonCore import vtkCommand
from vtkmodules.vtkIOGeometry import vtkAVSucdReader
from vtkmodules.test import Testing
from vtkmodules.util.misc import vtkGetDataRoot

VTK_DATA_ROOT = vtkGetDataRoot()


class TestArraySelectionObserved(Testing.vtkTest):
    def testStatusChangesReread(self):
        # Only binary UCD files go through the array selections.
        reader = vtkAVSucdReader(file_name=VTK_DATA_ROOT + "/Data/cellsnd.bin.inp")
        reads = []
        reader.AddObserver(vtkCommand.EndEvent, lambda *args: reads.append(1))

        reader.Update()
        self.assertEqual(len(reads), 1)
        self.assertEqual(reader.GetNumberOfCellArrays(), 2)
        reader.Update()
        self.assertEqual(len(reads), 1, "filling in the file's names made it read again")

        reader.SetCellArrayStatus("pressure", 0)
        reader.Update()
        self.assertEqual(len(reads), 2)
        self.assertIsNone(reader.GetOutput().GetCellData().GetArray("pressure"))

        reader.SetCellArrayStatus("pressure", 0)
        reader.Update()
        self.assertEqual(len(reads), 2, "the same setting made it read again")

        reader.SetPointArrayStatus("temperature", 0)
        reader.Update()
        self.assertEqual(len(reads), 3)
        self.assertIsNone(reader.GetOutput().GetPointData().GetArray("temperature"))


if __name__ == "__main__":
    Testing.main([(TestArraySelectionObserved, "test")])
